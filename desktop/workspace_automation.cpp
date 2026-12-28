#include <algorithm>
#include <QCryptographicHash>
#include <QDataStream>
#include <QFileInfo>
#include <QJsonDocument>
#include <QMessageBox>
#include <QSysInfo>
#include <QUrl>

#include "Application.h"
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

QByteArray fingerprint(const DesktopService &service, const workspace_record &workspace,
                       [[maybe_unused]] const WorkspaceCoordinator *prepared = nullptr) {
    QByteArray data;
    QDataStream out(&data, QIODevice::WriteOnly);
    out.setVersion(QDataStream::Qt_6_5);
    out << service.settings.fileName() << workspace.id << workspace.name;
    const auto &apps = service.catalog().applications;
#ifdef Q_OS_LINUX
    QHash<QString, QByteArray> digests;
#endif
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
#ifdef Q_OS_LINUX
            if (item.enabled && QFileInfo(app->path).suffix() == "desktop") {
                auto &digest = digests[app->path];
                try {
                    if (digest.isEmpty())
                        digest = Application::desktop_digest(app->path);
                } catch (const std::exception &) {
                    return {};
                }
                if (digest.isEmpty() || (prepared && !prepared->matches_desktop_digest(app->id, digest)))
                    return {};
                out << digest;
            }
#endif
        }
    }
    return QCryptographicHash::hash(data, QCryptographicHash::Sha256);
}

QByteArray local_consent(const DesktopService &service, const workspace_record &workspace,
                         const WorkspaceCoordinator *prepared = nullptr) {
    const auto machine = QSysInfo::machineUniqueId();
    const auto key = fingerprint(service, workspace, prepared);
    if (machine.isEmpty() || key.isEmpty())
        return {};
    return QCryptographicHash::hash(machine + key, QCryptographicHash::Sha256);
}

qint64 approved_login_workspace(const DesktopService &service, const WorkspaceCoordinator *prepared) {
    if (!service.is_ready() || service.restart_required() || !service.settings.value("behavior/autostart").toBool())
        return 0;
    const auto *record = find_workspace(service, service.settings.value(selected_key).toLongLong());
    if (!record)
        return 0;
    const auto key = local_consent(service, *record, prepared);
    return !key.isEmpty() && service.settings.value(consent_key).toByteArray() == key ? record->id : 0;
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
    QStringList lines;
    QStringList waiting;
    bool independent = false;
    for (const auto &item : workspace.items) {
        if (!item.enabled)
            continue;
        const auto name = workspace_item_label(item, service.catalog().applications);
        if (item.condition) {
            const auto &rule = *item.condition;
            if (rule.manual)
                lines << QCoreApplication::translate("Automation",
                                                     "Connect in “%1” and confirm the connection yourself.")
                             .arg(name);
            else
                lines << QCoreApplication::translate(
                             "Automation",
                             "In “%1”, Fora.Deck will click “%2” only if it sees “%3”. It will wait for “%4”.")
                             .arg(name, rule.button.label, rule.status.label, rule.ready_text);
        } else if (item.requires_ready) {
            // Keep the full destination and launch options available in the protected details.
            auto target = name;
            if (item.kind == workspace_item_kind::url)
                target = QUrl(item.target).host();
            else if (item.kind == workspace_item_kind::file || item.kind == workspace_item_kind::folder)
                target = QFileInfo(item.target).fileName();
            waiting << QCoreApplication::translate("Automation", "“%1”").arg(target.isEmpty() ? name : target);
        } else {
            independent = true;
        }
    }
    if (lines.isEmpty())
        return {};
    if (!waiting.isEmpty()) {
        const auto first = waiting.mid(0, 2).join(QStringLiteral(", "));
        lines << (waiting.size() <= 2
                      ? QCoreApplication::translate("Automation", "Once connected, open %1.").arg(first)
                      : QCoreApplication::translate("Automation", "Once connected, open %1 and %2 more.")
                            .arg(first, QString::number(waiting.size() - 2)));
    }
    if (independent)
        lines << QCoreApplication::translate("Automation", "Unchecked items may open even if the connection fails.");
    return lines.join('\n');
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
            details << app->path << app->arguments << app->working_directory;
            const auto profile = workspace_launch_profile(item, *app);
            if (item.browser_set) {
                details << QCoreApplication::translate("BrowserSet", "Launch profile") + " · " +
                               (profile.isEmpty() ? QCoreApplication::translate("BrowserSet", "Browser default")
                                                  : profile)
                        << (item.browser_set->private_window
                                ? QCoreApplication::translate("BrowserSet", "Private window")
                                : QCoreApplication::translate("BrowserSet", "Normal window"));
            } else if (profile != "configured") {
                details << profile;
            }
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
    return approved_login_workspace(service, nullptr);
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
        service.notify(QCoreApplication::translate(
            "Automation",
            "Couldn’t set up automatic runs. Check that the saved applications are available and try again."));
        return false;
    }
    const auto summary =
        QCoreApplication::translate("Automation", "Run “%1” each time you sign in on this computer? This replaces the "
                                                  "previous choice. Check everything that will open in Details.\n%2")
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
    if (service.login_run() == run_id) {
        if (runs.workspace_id() && approved_login_workspace(service, &runs) == runs.workspace_id())
            return true;
        service.notify(QCoreApplication::translate(
            "Automation", "Login workspace changed. Review it and approve automatic runs again."));
        return false;
    }
    if (!runs.automation_record())
        return true;
    const auto record = *runs.automation_record();
    const auto key = fingerprint(service, record, &runs);
    if (key.isEmpty())
        return false;
    if (!consent(parent, QCoreApplication::translate("Automation", "Check before running"),
                 action_summary(service, record), details_for(service, record),
                 QCoreApplication::translate("Automation", "Run once")))
        return false;
    return run_id == runs.run_id() && runs.awaiting_confirmation() && key == fingerprint(service, record, &runs);
}

void request_workspace_readiness(DesktopService &service, QWidget *parent, const quint64 run_id, const QString &client,
                                 const int timeout_seconds) {
    auto *runs = &service.workspace_runs();
    auto *dialog = new QMessageBox(
        QMessageBox::Question, QCoreApplication::translate("Automation", "Are you connected?"),
        QCoreApplication::translate("Automation", "Check the connection in “%1”. Confirm only if connected. You have "
                                                  "%2 seconds. This applies to this run only.")
            .arg(client, QString::number(timeout_seconds)),
        QMessageBox::Yes | QMessageBox::Cancel, parent);
    dialog->setObjectName("workspace_readiness");
    dialog->setProperty("foradeckPluginProtected", true);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setTextFormat(Qt::PlainText);
    dialog->button(QMessageBox::Yes)->setText(QCoreApplication::translate("Automation", "I’m connected"));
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
