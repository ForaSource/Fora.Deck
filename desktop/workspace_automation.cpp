#include <algorithm>
#include <QCryptographicHash>
#include <QDataStream>
#include <QJsonDocument>
#include <QMessageBox>
#include <QSysInfo>

#include "DesktopService.h"
#include "UiHelpers.h"
#include "workspace_automation.h"

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace {
constexpr auto selected_key = "automation/login_workspace";
constexpr auto consent_key = "automation/login_consent";
constexpr auto session_key = "automation/last_session";

const workspace_record *find_workspace(const DesktopService &service, const qint64 id) {
    const auto &records = service.catalog().workspaces;
    const auto found = std::ranges::find(records, id, &workspace_record::id);
    return found == records.cend() ? nullptr : &*found;
}

QByteArray fingerprint(const DesktopService &service, const workspace_record &workspace) {
    QByteArray data;
    QDataStream out(&data, QIODevice::WriteOnly);
    out.setVersion(QDataStream::Qt_6_5);
    out << service.settings.fileName() << workspace.id << workspace.name;
    const auto &apps = service.catalog().applications;
    for (const auto &item : workspace.items) {
        out << item.id << static_cast<int>(item.kind) << item.application_id << item.target << item.display_name
            << item.launch_profile << item.enabled << item.reuse_existing << item.requires_ready
            << item.placement.has_value() << item.browser_set.has_value() << item.condition.has_value();
        if (item.placement)
            out << item.placement->monitor_id << item.placement->geometry << item.placement->maximized;
        if (item.browser_set)
            out << item.browser_set->private_window << item.browser_set->urls;
        if (item.condition)
            out << QJsonDocument(foradeck::workspace_condition_json(*item.condition)).toJson(QJsonDocument::Compact);
        if (item.kind == workspace_item_kind::application) {
            const auto app = std::ranges::find(apps, item.application_id, &app_record::id);
            if (app == apps.cend()) {
                if (item.enabled)
                    return {};
                continue;
            }
            out << app->configuration_id << app->target_id << app->name << app->path << app->target_kind
                << app->executable_path << app->working_directory << app->arguments << app->default_launch_profile;
        }
    }
    return QCryptographicHash::hash(data, QCryptographicHash::Sha256);
}

QByteArray local_consent(const DesktopService &service, const workspace_record &workspace) {
    const auto machine = QSysInfo::machineUniqueId();
    const auto key = fingerprint(service, workspace);
    if (machine.isEmpty() || key.isEmpty())
        return {};
    return QCryptographicHash::hash(machine + key, QCryptographicHash::Sha256);
}

QByteArray login_session() {
    auto key = QSysInfo::bootUniqueId();
#ifdef Q_OS_WIN
    HANDLE raw = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &raw))
        return {};
    const std::unique_ptr<void, decltype(&CloseHandle)> token(raw, CloseHandle);
    TOKEN_STATISTICS info{};
    DWORD size = 0;
    if (!GetTokenInformation(token.get(), TokenStatistics, &info, sizeof(info), &size))
        return {};
    key += QByteArray::number(info.AuthenticationId.HighPart) + '/' + QByteArray::number(info.AuthenticationId.LowPart);
#else
    key += qgetenv("XDG_SESSION_ID");
#endif
    return key.isEmpty() ? QByteArray{} : QCryptographicHash::hash(key, QCryptographicHash::Sha256);
}

void revoke(DesktopService &service) {
    service.settings.remove(selected_key);
    service.settings.remove(consent_key);
    service.settings.sync();
}

bool consent(QWidget *parent, const QString &title, const QString &summary, const QString &details,
             const QString &action) {
    QMessageBox dialog(QMessageBox::Question, title, summary, QMessageBox::Yes | QMessageBox::Cancel, parent);
    dialog.setObjectName("workspace_consent");
    dialog.setProperty("foradeckPluginProtected", true);
    dialog.setTextFormat(Qt::PlainText);
    if (!details.isEmpty())
        dialog.setDetailedText(details);
    dialog.button(QMessageBox::Yes)->setText(action);
    dialog.setDefaultButton(QMessageBox::Cancel);
    dialog.setEscapeButton(QMessageBox::Cancel);
    return dialog.exec() == QMessageBox::Yes;
}

QString action_summary(const DesktopService &service, const workspace_record &workspace) {
    for (const auto &item : workspace.items) {
        if (!item.condition)
            continue;
        const auto client = workspace_item_label(item, service.catalog().applications);
        const auto &rule = *item.condition;
        if (rule.manual)
            return QCoreApplication::translate("Automation",
                                               "Confirm readiness manually in %1 before dependent resources open.")
                .arg(client);
        return QCoreApplication::translate("Automation",
                                           "In %1, press “%2” only when the status reads “%3”. Wait for “%4”.")
            .arg(client, rule.button.label, rule.status.label, rule.ready_text);
    }
    return {};
}

QString details_for(const DesktopService &service, const workspace_record &workspace) {
    QStringList details;
    for (const auto &item : workspace.items) {
        if (!item.enabled)
            continue;
        const auto &apps = service.catalog().applications;
        details.append((workspace_item_label(item, apps) + "  " + workspace_action_label(item)).trimmed());
        const auto app = std::ranges::find(apps, item.application_id, &app_record::id);
        if (app != apps.cend()) {
            details << app->path << app->arguments << app->working_directory
                    << (item.launch_profile.isEmpty() ? app->default_launch_profile : item.launch_profile);
        } else {
            details << item.target;
        }
        if (item.browser_set)
            details << item.browser_set->urls;
    }
    details.removeAll({});
    return details.join('\n');
}
}

QString workspace_action_label(const workspace_item &item) {
    if (item.requires_ready)
        return QCoreApplication::translate("Automation", "After readiness");
    if (item.condition) {
        if (item.condition->manual)
            return QCoreApplication::translate("Automation", "Manual check");
        return QCoreApplication::translate("Automation", "%1 → %2")
            .arg(item.condition->button.label, item.condition->ready_text);
    }
    return {};
}

qint64 login_workspace_id(const DesktopService &service) {
    if (!service.is_ready() || service.restart_required() || !service.settings.value("behavior/autostart").toBool())
        return 0;
    const auto *record = find_workspace(service, service.settings.value(selected_key).toLongLong());
    if (!record)
        return 0;
    const auto key = local_consent(service, *record);
    return !key.isEmpty() && service.settings.value(consent_key).toByteArray() == key ? record->id : 0;
}

bool set_login_workspace(DesktopService &service, QWidget *parent, const qint64 workspace_id,
                         const std::function<bool()> &still_allowed) {
    const auto available = [&] {
        return (!still_allowed || still_allowed()) && service.is_ready() && !service.profile_busy() &&
               !service.restart_required() && !service.saving_catalog() && !service.workspace_runs().active() &&
               !service.is_scenario_active();
    };
    if (!available())
        return false;
    if (!workspace_id) {
        if (!consent(parent, QCoreApplication::translate("Automation", "Stop running at login"),
                     QCoreApplication::translate("Automation", "Stop running the selected workspace at login?"), {},
                     QCoreApplication::translate("Automation", "Stop repeating")) ||
            !available())
            return false;
        revoke(service);
        return service.settings.status() == QSettings::NoError;
    }
    if (!service.settings.value("behavior/autostart").toBool()) {
        service.notify(QCoreApplication::translate("Automation", "Enable Start at login in Settings first."));
        return false;
    }
    const auto *record = find_workspace(service, workspace_id);
    if (!record)
        return false;
    const auto key = local_consent(service, *record);
    if (key.isEmpty() || login_session().isEmpty()) {
        service.notify(QCoreApplication::translate("Automation", "Check the client, saved targets and login session."));
        return false;
    }
    const auto summary =
        QCoreApplication::translate("Automation", "Run “%1” once per login on this computer? This replaces any "
                                                  "previous login workspace. Review all targets in Details.\n%2")
            .arg(record->name, action_summary(service, *record));
    if (!consent(parent, QCoreApplication::translate("Automation", "Run at login"), summary,
                 details_for(service, *record), QCoreApplication::translate("Automation", "Allow automatic runs")) ||
        !available() || !service.settings.value("behavior/autostart").toBool())
        return false;
    record = find_workspace(service, workspace_id);
    if (!record || key != local_consent(service, *record))
        return false;
    service.settings.setValue(selected_key, workspace_id);
    service.settings.setValue(consent_key, key);
    service.settings.sync();
    if (service.settings.status() == QSettings::NoError)
        return true;
    revoke(service);
    return false;
}

void schedule_login_workspace(DesktopService &service) {
    if (!service.settings.contains(selected_key))
        return;
    // Wait for the initial catalog and any start-up inventory. Do not retry a refused or cancelled run.
    auto *timer = new QTimer(&service);
    const QDeadlineTimer deadline(60000);
    QObject::connect(timer, &QTimer::timeout, &service, [&service, timer, deadline] {
        if ((!service.is_ready() || service.is_discovering() || service.profile_busy()) && !deadline.hasExpired())
            return;
        timer->stop();
        timer->deleteLater();
        const auto id = login_workspace_id(service);
        const auto session = login_session();
        if (!id || session.isEmpty() || deadline.hasExpired() || service.workspace_runs().active() ||
            service.is_scenario_active() || service.settings.value(session_key).toByteArray() == session)
            return;
        service.settings.setValue(session_key, session);
        service.settings.sync();
        if (service.settings.status() == QSettings::NoError)
            service.login_workspace_run = service.prepare_workspace(id);
    });
    timer->start(300);
}

void monitor_workspace_permissions(DesktopService &service) {
    auto &runs = service.workspace_runs();
    auto key = std::make_shared<QByteArray>();
    QObject::connect(&runs, &WorkspaceCoordinator::changed, &service, [key, &service, &runs] {
        if (!runs.active())
            key->clear();
        else if (key->isEmpty() && runs.automation_record())
            *key = fingerprint(service, *runs.automation_record());
    });
    const auto verify = [key, &service, &runs] {
        if (!service.is_ready() || service.profile_busy() || service.restart_required())
            return;
        if (service.settings.contains(selected_key) && !login_workspace_id(service)) {
            revoke(service);
            service.notify(QCoreApplication::translate(
                "Automation", "Login workspace changed. Review it and approve automatic runs again."));
        }
        if (runs.active() && runs.automation_record()) {
            const auto &record = *runs.automation_record();
            const auto *saved = find_workspace(service, record.id);
            if ((record.id && (!saved || *saved != record)) || fingerprint(service, record) != *key)
                runs.cancel();
        }
    };
    QObject::connect(&service, &DesktopService::catalog_changed, &service, verify);
    QObject::connect(&service, &DesktopService::appearance_changed, &service, verify);
}

bool confirm_workspace_automation(DesktopService &service, QWidget *parent, const quint64 run_id) {
    auto &runs = service.workspace_runs();
    if (run_id != runs.run_id() || !runs.awaiting_confirmation())
        return false;
    if (!runs.automation_record())
        return true;
    const auto record = *runs.automation_record();
    if (service.login_run() == run_id && record.id && login_workspace_id(service) == record.id)
        return true;
    const auto key = fingerprint(service, record);
    if (!consent(parent, QCoreApplication::translate("Automation", "Review recorded actions"),
                 action_summary(service, record), details_for(service, record),
                 QCoreApplication::translate("Automation", "Run once")))
        return false;
    return run_id == runs.run_id() && runs.awaiting_confirmation() && key == fingerprint(service, record);
}

void request_workspace_readiness(DesktopService &service, QWidget *parent, const quint64 run_id, const QString &client,
                                 const int timeout_seconds) {
    auto *runs = &service.workspace_runs();
    auto *dialog = new QMessageBox(
        QMessageBox::Question, QCoreApplication::translate("Automation", "Confirm readiness"),
        QCoreApplication::translate(
            "Automation",
            "Verify the connection in %1 yourself. Continue only when ready. You have %2 s to confirm for this run.")
            .arg(client)
            .arg(timeout_seconds),
        QMessageBox::Yes | QMessageBox::Cancel, parent);
    dialog->setObjectName("workspace_readiness");
    dialog->setProperty("foradeckPluginProtected", true);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setTextFormat(Qt::PlainText);
    dialog->button(QMessageBox::Yes)->setText(QCoreApplication::translate("Automation", "Ready now"));
    dialog->setDefaultButton(QMessageBox::Cancel);
    dialog->setEscapeButton(QMessageBox::Cancel);
    QObject::connect(dialog, &QMessageBox::finished, runs,
                     [runs, run_id](const int result) { runs->confirm_readiness(run_id, result == QMessageBox::Yes); });
    QObject::connect(runs, &WorkspaceCoordinator::changed, dialog, [runs, dialog, run_id] {
        if (runs->run_id() != run_id || !runs->awaiting_readiness())
            dialog->reject();
    });
    dialog->open();
}
