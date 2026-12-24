#ifdef _WIN32
#include <windows.h>
#include <objbase.h>

#include <uiautomation.h>
#include <wrl/client.h>
#endif

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>

#include "workspace_action.h"

QString workspace_application_key(const QString &executable) {
    if (executable.isEmpty())
        return {};
    const auto path = QDir::fromNativeSeparators(executable).toCaseFolded();
    return QString::fromLatin1(QCryptographicHash::hash(path.toUtf8(), QCryptographicHash::Sha256).toHex());
}

#ifdef Q_OS_WIN
#include "native_dpi_scope.h"

namespace {
using Microsoft::WRL::ComPtr;
using element = ComPtr<IUIAutomationElement>;

class AutomationSession {
    // UI Automation providers can block on their window thread. Only create a session on a worker.
    const HRESULT initialized = CoInitializeEx(nullptr, COINIT_MULTITHREADED);

public:
    ComPtr<IUIAutomation2> automation;
    element root;
    QString window_class;
    QString window_id;

    AutomationSession(const AutomationSession &) = delete;
    AutomationSession &operator=(const AutomationSession &) = delete;

    ~AutomationSession() {
        root.Reset();
        automation.Reset();
        if (SUCCEEDED(initialized))
            CoUninitialize();
    }

    using string_property = HRESULT (STDMETHODCALLTYPE IUIAutomationElement::*)(BSTR *);
    static QString property(const element &item, const string_property get) {
        BSTR raw = nullptr;
        const auto result = (item.Get()->*get)(&raw);
        const std::unique_ptr<OLECHAR, decltype(&SysFreeString)> text(raw, SysFreeString);
        if (FAILED(result) || !raw || SysStringLen(raw) > 256)
            return {};
        return QString::fromWCharArray(raw, SysStringLen(raw));
    }

    static bool eligible(const element &item, const qint64 pid, const int role) {
        int process_id = 0;
        CONTROLTYPEID type = 0;
        BOOL password = TRUE;
        BOOL offscreen = TRUE;
        return item && SUCCEEDED(item->get_CurrentProcessId(&process_id)) && process_id == pid &&
               SUCCEEDED(item->get_CurrentControlType(&type)) && type == role &&
               SUCCEEDED(item->get_CurrentIsPassword(&password)) && !password &&
               SUCCEEDED(item->get_CurrentIsOffscreen(&offscreen)) && !offscreen;
    }

    explicit AutomationSession(const workspace_window &window) {
        if (FAILED(initialized) || !valid_workspace_action_window(window) ||
            FAILED(CoCreateInstance(__uuidof(CUIAutomation8), nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(automation.GetAddressOf()))))
            return;
        automation->put_ConnectionTimeout(1500);
        automation->put_TransactionTimeout(1500);
        if (FAILED(automation->ElementFromHandle(reinterpret_cast<HWND>(window.handle), root.GetAddressOf())) || !root)
            return;
        window_class = property(root, &IUIAutomationElement::get_CurrentClassName);
        window_id = property(root, &IUIAutomationElement::get_CurrentAutomationId);
    }

    workspace_control describe(const element &item) const {
        ComPtr<IUIAutomationTreeWalker> walker;
        element parent;
        if (FAILED(automation->get_ControlViewWalker(walker.GetAddressOf())) || !walker ||
            FAILED(walker->GetParentElement(item.Get(), parent.GetAddressOf())) || !parent)
            return {};
        return {property(item, &IUIAutomationElement::get_CurrentAutomationId),
                property(item, &IUIAutomationElement::get_CurrentClassName),
                property(parent, &IUIAutomationElement::get_CurrentAutomationId),
                property(parent, &IUIAutomationElement::get_CurrentClassName),
                {}};
    }

    element unique_control(const workspace_window &window, workspace_control match, const int role) const {
        const auto label = std::exchange(match.label, {});
        VARIANT type{};
        type.vt = VT_I4;
        type.lVal = role;
        ComPtr<IUIAutomationCondition> by_role;
        ComPtr<IUIAutomationElementArray> controls;
        int count = 0;
        if (FAILED(automation->CreatePropertyCondition(UIA_ControlTypePropertyId, type, by_role.GetAddressOf())) ||
            !by_role || FAILED(root->FindAll(TreeScope_Descendants, by_role.Get(), controls.GetAddressOf())) ||
            !controls || FAILED(controls->get_Length(&count)) || count > 256)
            return {};
        element found;
        for (int index = 0; index < count; ++index) {
            element candidate;
            if (FAILED(controls->GetElement(index, candidate.GetAddressOf())) || !candidate)
                return {};
            if (!eligible(candidate, window.pid, role) || describe(candidate) != match)
                continue;
            if (role == UIA_ButtonControlTypeId && property(candidate, &IUIAutomationElement::get_CurrentName) != label)
                continue;
            if (found)
                return {};
            found = std::move(candidate);
        }
        return found;
    }
};

ComPtr<IUIAutomationInvokePattern> invoke_pattern(const element &button) {
    ComPtr<IUIAutomationInvokePattern> action;
    BOOL enabled = FALSE;
    if (!button || FAILED(button->get_CurrentIsEnabled(&enabled)) || !enabled ||
        FAILED(button->GetCurrentPatternAs(UIA_InvokePatternId, IID_PPV_ARGS(action.GetAddressOf()))))
        return {};
    return action;
}
}

std::optional<workspace_selection> pick_workspace_control(const QString &executable, const bool button,
                                                          const std::optional<QPoint> physical_point, QString *issue) {
    const auto fail = [issue](const QString &reason) -> std::optional<workspace_selection> {
        if (issue)
            *issue = reason;
        return {};
    };
    // Both the picker and UI Automation use physical pixels, even on a DPI-virtualized worker.
    const NativeDpiScope native_dpi;
    POINT point{};
    if (physical_point)
        point = {physical_point->x(), physical_point->y()};
    else if (!GetPhysicalCursorPos(&point))
        return {};
    const auto owner = GetAncestor(WindowFromPhysicalPoint(point), GA_ROOT);
    if (!owner || executable.isEmpty())
        return fail(QCoreApplication::translate("Automation", "Open the application and point inside its window."));
    const auto window = workspace_action_window(reinterpret_cast<quintptr>(owner));
    if (workspace_application_key(window.executable) != workspace_application_key(executable))
        return fail(QCoreApplication::translate("Automation", "Point inside the application you chose."));
    const AutomationSession session(window);
    const auto role = button ? UIA_ButtonControlTypeId : UIA_TextControlTypeId;
    element picked;
    if (!session.root || session.window_class.isEmpty())
        return fail(
            QCoreApplication::translate("Automation", "Windows can’t read this window. Choose manual confirmation."));
    if (FAILED(session.automation->ElementFromPoint(point, picked.GetAddressOf())) ||
        !AutomationSession::eligible(picked, window.pid, role))
        return fail(QCoreApplication::translate(
            "Automation", "Point directly at the button or the text that shows the connection status."));
    auto control = session.describe(picked);
    control.label = AutomationSession::property(picked, &IUIAutomationElement::get_CurrentName);
    const auto unique = session.unique_control(window, control, role);
    BOOL same = FALSE;
    if (!unique || FAILED(session.automation->CompareElements(picked.Get(), unique.Get(), &same)) || !same)
        return fail(QCoreApplication::translate(
            "Automation", "Several items look alike. Choose a different one or confirm the connection yourself."));
    if (button && !invoke_pattern(unique))
        return fail(QCoreApplication::translate(
            "Automation",
            "This button can’t be clicked. Check that it’s available or confirm the connection yourself."));
    if (control.label.trimmed().isEmpty() || control.label.size() > 128 || !valid_workspace_action_window(window))
        return fail(
            QCoreApplication::translate("Automation", "Keep the window open and choose a short, visible label."));
    return workspace_selection{window, session.window_class, session.window_id, std::move(control)};
}

workspace_observation inspect_workspace_condition(const workspace_window &window, const workspace_condition &condition,
                                                  const bool allow_press, const std::function<bool()> &current) {
    if (!current() || condition.manual || !foradeck::valid_workspace_condition(condition) ||
        workspace_application_key(window.executable) != condition.application_key)
        return workspace_observation::failed;
    const AutomationSession session(window);
    if (!session.root || session.window_class != condition.window_class || session.window_id != condition.window_id)
        return workspace_observation::failed;
    const auto status = session.unique_control(window, condition.status, UIA_TextControlTypeId);
    if (!status)
        return workspace_observation::waiting;
    const auto state = AutomationSession::property(status, &IUIAutomationElement::get_CurrentName);
    if (state == condition.ready_text && current() && valid_workspace_action_window(window))
        return workspace_observation::ready;
    if (!allow_press || state != condition.status.label)
        return workspace_observation::waiting;
    const auto button = session.unique_control(window, condition.button, UIA_ButtonControlTypeId);
    const auto action = invoke_pattern(button);
    if (!action)
        return workspace_observation::waiting;
    // A client may already be connecting, or a toggle may have become Disconnect during the lookup.
    if (AutomationSession::property(status, &IUIAutomationElement::get_CurrentName) != condition.status.label ||
        AutomationSession::property(button, &IUIAutomationElement::get_CurrentName) != condition.button.label ||
        !valid_workspace_action_window(window) || !current())
        return workspace_observation::failed;
    return SUCCEEDED(action->Invoke()) ? workspace_observation::invoked : workspace_observation::failed;
}

#else
std::optional<workspace_selection> pick_workspace_control(const QString &, bool, std::optional<QPoint>, QString *) {
    return {};
}

workspace_observation inspect_workspace_condition(const workspace_window &, const workspace_condition &, bool,
                                                  const std::function<bool()> &) {
    return workspace_observation::unavailable;
}
#endif
