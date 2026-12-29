#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <iterator>
#include <QTimer>
#include <QWinEventNotifier>
#include <string>
#include <utility>
#include <vector>

#include "RegistryScan.h"

namespace foradeck {

namespace detail {

struct discovered_application {
    std::filesystem::path executable;
};

struct scan_result {
    std::vector<discovered_application> entries;
    std::vector<scan_issue> issues;
};

bool RegistryTargets::OrdinalLess::operator()(const std::wstring &left, const std::wstring &right) const {
    return CompareStringOrdinal(left.c_str(), -1, right.c_str(), -1, TRUE) == CSTR_LESS_THAN;
}

struct RegistryKey {
    HKEY handle = nullptr;
    RegistryKey() = default;
    RegistryKey(const RegistryKey &) = delete;
    RegistryKey &operator=(const RegistryKey &) = delete;
    ~RegistryKey() {
        if (handle)
            RegCloseKey(handle);
    }
};

bool absent(const LSTATUS status) {
    return status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND;
}

class AppPathsWatcher final : public QObject {
    HKEY root;
    REGSAM view;
    std::unique_ptr<void, decltype(&CloseHandle)> event{CreateEventW(nullptr, FALSE, FALSE, nullptr), CloseHandle};
    RegistryKey key;
    QWinEventNotifier notifier;
    QTimer retry;
    std::function<void()> changed;

    void subscribe() {
        if (!event)
            return;
        if (!key.handle && RegOpenKeyExW(root, app_paths_key, 0, KEY_NOTIFY | view, &key.handle) != ERROR_SUCCESS) {
            retry.start();
            return;
        }
        // One notification consumes one registration. Only rearm after the auto-reset event fires.
        if (RegNotifyChangeKeyValue(key.handle, TRUE,
                                    REG_NOTIFY_CHANGE_NAME | REG_NOTIFY_CHANGE_LAST_SET | REG_NOTIFY_CHANGE_SECURITY,
                                    event.get(), TRUE) != ERROR_SUCCESS) {
            notifier.setEnabled(false);
            RegCloseKey(std::exchange(key.handle, nullptr));
            retry.start();
            return;
        }
        notifier.setEnabled(true);
    }

public:
    AppPathsWatcher(HKEY root, REGSAM view, std::function<void()> changed, QObject *parent)
        : QObject(parent), root(root), view(view), changed(std::move(changed)) {
        retry.setSingleShot(true);
        retry.setInterval(30000);
        notifier.setHandle(event.get());
        connect(&notifier, &QWinEventNotifier::activated, this, [this] {
            subscribe();
            this->changed();
        });
        connect(&retry, &QTimer::timeout, this, [this] {
            subscribe();
            if (notifier.isEnabled())
                this->changed();
        });
        subscribe();
    }
};

std::wstring read_string(const HKEY key, const wchar_t *const name, const registry_source &source,
                         std::vector<scan_issue> &issues) {
    // RegGetValue automatically expands variables in REG_EXPAND_SZ.
    constexpr DWORD flags = RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ;
    DWORD bytes = 0;
    auto status = RegGetValueW(key, nullptr, name, flags, nullptr, nullptr, &bytes);
    if (absent(status))
        return {};
    if (status != ERROR_SUCCESS) {
        issues.push_back({source, name ? name : L"(Default)", status});
        return {};
    }
    // The installer may resize the value between the two reads.
    for (int attempt = 0; attempt != 4; ++attempt) {
        constexpr DWORD max_bytes = 64 * 1024;
        if (bytes > max_bytes) {
            issues.push_back({source, L"Registry string exceeds 64 KiB", ERROR_MORE_DATA});
            return {};
        }
        if (bytes % sizeof(wchar_t) != 0) {
            issues.push_back({source, L"Invalid UTF-16 byte count", ERROR_INVALID_DATA});
            return {};
        }
        // Read directly into the string to avoid a separate buffer and a copy.
        std::wstring value(std::max<std::size_t>(1, bytes / sizeof(wchar_t)), L'\0');
        DWORD capacity = static_cast<DWORD>(value.size() * sizeof(wchar_t));
        status = RegGetValueW(key, nullptr, name, flags, nullptr, value.data(), &capacity);
        if (status == ERROR_SUCCESS) {
            const auto end = value.find(L'\0');
            if (end == std::wstring::npos) {
                status = ERROR_INVALID_DATA;
                break;
            }
            value.resize(end);
            return value;
        }
        if (absent(status))
            return {};
        if (status != ERROR_MORE_DATA)
            break;
        bytes = capacity;
    }
    issues.push_back({source, name ? name : L"(Default)", status});
    return {};
}

template <class Visitor>
void visit_subkeys(const registry_scope scope, const wchar_t *const branch, std::vector<scan_issue> &issues,
                   const RegistryTargets &targets, const Visitor &visitor) {
    const HKEY root = scope == registry_scope::current_user ? HKEY_CURRENT_USER : HKEY_LOCAL_MACHINE;
    // These flags are ignored on 32-bit Windows, so duplicate entries are possible.
    for (REGSAM view : {KEY_WOW64_64KEY, KEY_WOW64_32KEY}) {
        if (targets.cancelled())
            return;
        registry_source source{scope, view, branch};
        RegistryKey parent;
        auto status = RegOpenKeyExW(root, branch, 0, KEY_READ | view, &parent.handle);
        if (absent(status))
            continue;
        if (status != ERROR_SUCCESS) {
            issues.push_back({source, L"RegOpenKeyExW", status});
            continue;
        }
        // A subkey name fits in 256 characters including the null terminator.
        for (DWORD index = 0; !targets.cancelled(); ++index) {
            wchar_t name[256]{};
            DWORD length = static_cast<DWORD>(std::size(name));
            status = RegEnumKeyExW(parent.handle, index, name, &length, nullptr, nullptr, nullptr, nullptr);
            if (status == ERROR_NO_MORE_ITEMS)
                break;
            if (status != ERROR_SUCCESS) {
                issues.push_back({source, L"RegEnumKeyExW", status});
                break;
            }
            if (targets.cancelled())
                return;
            registry_source child_source{scope, view, std::wstring(branch) + L"\\" + std::wstring(name, length)};
            RegistryKey child;
            status = RegOpenKeyExW(parent.handle, name, 0, KEY_READ | view, &child.handle);
            if (absent(status))
                continue; // The subkey was deleted during enumeration.
            if (status != ERROR_SUCCESS) {
                issues.push_back({child_source, L"RegOpenKeyExW", status});
                continue;
            }
            if (!targets.cancelled())
                visitor(child.handle, std::wstring(name, length), child_source);
        }
    }
}

bool equal_ignore_case(const std::wstring &lhs, const std::wstring &rhs) {
    return CompareStringOrdinal(lhs.c_str(), -1, rhs.c_str(), -1, TRUE) == CSTR_EQUAL;
}

std::wstring trim_path(std::wstring value) {
    const auto first = value.find_first_not_of(L" \t\r\n");
    if (first == std::wstring::npos)
        return {};
    const auto last = value.find_last_not_of(L" \t\r\n");
    value.erase(last + 1);
    value.erase(0, first);
    if (value.size() >= 2 && value.front() == L'"' && value.back() == L'"') {
        value.pop_back();
        value.erase(0, 1);
    }
    return value;
}

void scan_app_paths(const registry_scope scope, scan_result &result, RegistryTargets &targets) {
    visit_subkeys(scope, app_paths_key, result.issues, targets,
                  [&](const HKEY key, const std::wstring &, const registry_source &source) {
                      auto value = trim_path(read_string(key, nullptr, source, result.issues));
                      if (value.empty() || targets.cancelled())
                          return;
                      std::filesystem::path path(value);
                      // Windows дополняет отсутствующее расширение App Paths суффиксом .exe.
                      if (path.extension().empty())
                          path += L".exe";
                      if (!path.is_absolute() || !equal_ignore_case(path.extension().native(), L".exe")) {
                          result.issues.push_back({source, L"Invalid App Paths EXE", ERROR_INVALID_DATA});
                          return;
                      }
                      path = path.lexically_normal();
                      const DWORD attributes = GetFileAttributesW(path.c_str());
                      if (attributes == INVALID_FILE_ATTRIBUTES) {
                          const auto error = static_cast<LSTATUS>(GetLastError());
                          result.issues.push_back({source, L"GetFileAttributesW", error, absent(error), path.native()});
                          return;
                      }
                      if ((attributes & FILE_ATTRIBUTE_DIRECTORY) != 0)
                          return;
                      if (targets.accept(path.native()))
                          result.entries.push_back({std::move(path)});
                  });
}

std::vector<::Application> make_applications(scan_result scan, std::vector<scan_issue> *const issues,
                                             const registry_progress &progress, const std::atomic_bool &cancelled) {
    if (issues) {
        issues->insert(issues->end(), std::make_move_iterator(scan.issues.begin()),
                       std::make_move_iterator(scan.issues.end()));
    }
    std::vector<::Application> applications;
    applications.reserve(scan.entries.size());
    if (progress && !progress(0, scan.entries.size()))
        return {};
    for (const auto &entry : scan.entries) {
        if (cancelled.load())
            return {};
        // The Application constructor reads the EXE name itself.
        applications.emplace_back(entry.executable);
        if (progress && !progress(applications.size(), scan.entries.size()))
            return {};
    }
    return applications;
}

} // namespace detail

std::unique_ptr<QObject> watch_app_paths(std::function<void()> changed) {
    auto subscriptions = std::make_unique<QObject>();
    for (const auto root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE})
        for (const REGSAM view : {KEY_WOW64_32KEY, KEY_WOW64_64KEY})
            new detail::AppPathsWatcher(root, view, changed, subscriptions.get());
    return subscriptions;
}

std::vector<::Application> scan_registry_applications(std::vector<scan_issue> *const issues,
                                                      const registry_progress &progress) {
    const std::atomic_bool cancelled{false};
    return scan_registry_applications(issues, progress, cancelled);
}

std::vector<::Application> scan_registry_applications(std::vector<scan_issue> *const issues,
                                                      const registry_progress &progress,
                                                      const std::atomic_bool &cancelled) {
    detail::scan_result scan;
    detail::RegistryTargets targets(cancelled);
    detail::scan_app_paths(registry_scope::current_user, scan, targets);
    detail::scan_app_paths(registry_scope::local_machine, scan, targets);
    if (cancelled.load())
        return {};
    return detail::make_applications(std::move(scan), issues, progress, cancelled);
}

} // namespace foradeck
