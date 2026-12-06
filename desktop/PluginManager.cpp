#include <algorithm>
#include <atomic>
#include <QCheckBox>
#include <QComboBox>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonValue>
#include <QLabel>
#include <QListWidget>
#include <QMessageBox>
#include <QPluginLoader>
#include <QPointer>
#include <QPromise>
#include <QPushButton>
#include <QSaveFile>
#include <QScopeGuard>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QTimer>
#include <QVBoxLayout>

#include "../sdk/foradeck/plugin_v1.h"
#include "DesktopService.h"
#include "PluginManager.h"
#include "PluginRunner.h"

namespace {
const QString external_manifests_key = QStringLiteral("sources/external_manifests");
using foradeck::plugin_kind;
using foradeck::plugin_package;
using foradeck::plugin::PluginHost;
using foradeck::plugin::PluginV1;

const QStringList collections{"catalog.applications", "catalog.tags", "catalog.savedFilters", "workspaces",
                              "scenarios"};

QString message(const char *text) {
    return QCoreApplication::translate("Fora.Deck", text);
}

QString trust_label(const plugin_kind kind) {
    return kind == plugin_kind::native ? message("C++: no isolation") : message("JavaScript: isolated");
}

QJsonObject error_reply(const QString &code) {
    return {{"error", QJsonObject{{"code", code}}}};
}

QLabel *plain_label(const QString &text, QWidget *parent = nullptr) {
    auto *label = new QLabel(text, parent);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    return label;
}

QString approval_path(const DesktopService &service) {
    return QFileInfo(service.settings.fileName()).dir().filePath("plugin-authorizations.ini");
}

QString verified_native_image(const QString &profile_directory, const plugin_package &package,
                              const QByteArray &entry) {
    const QDir profile(QFileInfo(profile_directory).canonicalFilePath());
    const auto relative = ".native-plugin-cache/" + QString::fromLatin1(package.digest.toHex());
    const auto directory = profile.filePath(relative);
    if (QFileInfo(profile.filePath(".native-plugin-cache")).isSymLink() || !profile.mkpath(relative) ||
        QFileInfo(directory).canonicalFilePath() != directory)
        return {};
    const auto filename = QDir(directory).filePath(foradeck::plugin_entry_name(package.kind));
    if (QFileInfo(filename).isSymLink())
        return {};
    QFile existing(filename);
    if (existing.open(QIODevice::ReadOnly) && existing.size() == entry.size() && existing.readAll() == entry)
        return filename;
    existing.close();
    QSaveFile copy(filename);
    if (!copy.open(QIODevice::WriteOnly) || copy.write(entry) != entry.size() || !copy.commit())
        return {};
    return filename;
}

QString collection_name(const QString &name) {
    if (name == "catalog.applications")
        return message("Applications");
    if (name == "catalog.tags")
        return message("Tags");
    if (name == "catalog.savedFilters")
        return message("Saved filters");
    if (name == "workspaces")
        return message("Workspaces");
    return message("Scenarios");
}

const QList<QPair<QString, const char *>> capabilities{
    {"read", QT_TRANSLATE_NOOP("Fora.Deck", "Read basic data")},
    {"readSensitive", QT_TRANSLATE_NOOP("Fora.Deck", "Read sensitive record details")},
    {"edit", QT_TRANSLATE_NOOP("Fora.Deck", "Propose additions and edits")},
    {"changeTargets", QT_TRANSLATE_NOOP("Fora.Deck", "Propose changing launch targets")},
    {"remove", QT_TRANSLATE_NOOP("Fora.Deck", "Propose removals")}};

class NativeHost final : public PluginHost {
public:
    using Dispatch =
        std::function<void(const QString &, const QJsonObject &, std::function<void(const QJsonObject &)>)>;
    explicit NativeHost(Dispatch dispatch) : dispatch(std::move(dispatch)) {}

    void deliver(const QString &event, const QJsonObject &data) {
        const auto snapshot = *handlers;
        for (auto it = snapshot.cbegin(); it != snapshot.cend(); ++it)
            if (it->first == event && handlers->contains(it.key()))
                it->second(data);
    }

    void disconnect() { handlers->clear(); }

protected:
    Reply request(const QString &method, const QJsonObject &parameters) override {
        auto promise = std::make_shared<QPromise<QJsonObject>>();
        promise->start();
        auto future = promise->future();
        dispatch(method, parameters, [promise](const QJsonObject &reply) {
            promise->addResult(reply);
            promise->finish();
        });
        return future;
    }

    Unsubscribe subscribe(const QString &event, Handler handler) override {
        const auto id = ++next_handler;
        handlers->insert(id, {event, std::move(handler)});
        return [weak = std::weak_ptr(handlers), id] {
            if (auto active = weak.lock())
                active->remove(id);
        };
    }

private:
    Dispatch dispatch;
    std::shared_ptr<QHash<quint64, QPair<QString, Handler>>> handlers =
        std::make_shared<QHash<quint64, QPair<QString, Handler>>>();
    quint64 next_handler = 0;
};
}

struct PluginManager::Session {
    std::shared_ptr<std::atomic_bool> active = std::make_shared<std::atomic_bool>(true);
    plugin_package package;
    QSet<QString> grants;
    QDeadlineTimer interaction;
    QSet<QString> pending;
    std::unique_ptr<PluginRunner> runner;
    std::unique_ptr<QPluginLoader> native_loader;
    std::unique_ptr<NativeHost> native_host;
    PluginV1 *native = nullptr;
    bool ready = false;
    int native_dispatch_depth = 0;
    bool native_stop_pending = false;
};

PluginManager::PluginManager(DesktopService &service, QWidget &window)
    : QObject(&window), service(service), window(window), approvals(approval_path(service), QSettings::IniFormat),
      profile_directory(QFileInfo(service.settings.fileName()).absolutePath()), presentation(&service),
      catalog(service, &window, this) {
    presentation.set_main_window(&window);
    approvals.setFallbacksEnabled(false);
    connect(&service, &DesktopService::catalog_changed, this, &PluginManager::synchronize, Qt::QueuedConnection);
    connect(&service, &DesktopService::profile_state_changed, this, &PluginManager::synchronize, Qt::QueuedConnection);
    connect(&service, &DesktopService::profile_state_changed, this, [this] {
        if (this->service.restart_required() && !profile_invalidated) {
            profile_invalidated = true;
            while (!sessions.empty())
                stop(sessions.begin()->first);
            approvals.clear();
            approvals.sync();
            emit status_changed();
        }
    });
    connect(&service, &DesktopService::operation_changed, this, [this](const operation_result &operation) {
        if (operation.operation != "profile_restore")
            return;
        if (operation.state == operation_state::loading) {
            profile_suspended = true;
            QStringList scripts;
            for (const auto &[id, session] : sessions)
                if (session->runner)
                    scripts.append(id);
            for (const auto &id : scripts)
                stop(id);
        } else {
            profile_suspended = false;
            synchronize();
        }
    });
    connect(&catalog, &PluginCatalog::collection_changed, this,
            [this](const QString &collection, const bool sensitive_only) {
                if (profile_suspended || profile_invalidated)
                    return;
                QStringList ids;
                for (const auto &[id, session] : sessions)
                    if (session->grants.contains(collection + ".read") &&
                        (!sensitive_only || session->grants.contains(collection + ".readSensitive")))
                        ids.append(id);
                for (const auto &id : ids) {
                    if (const auto current = sessions.find(id); current != sessions.end())
                        send_event(current->second, collection + ".changed", {});
                }
            });
    connect(&presentation, &PluginPresentation::changed, this, &PluginManager::status_changed);
    connect(&presentation, &PluginPresentation::interaction, this, [this](const QString &id, const QJsonObject &data) {
        if (const auto session = sessions.find(id); session != sessions.end()) {
            session->second->interaction = QDeadlineTimer(5000);
            send_event(session->second, "ui.panels.interaction", data);
        }
    });
    update_presentation();
    refresh();
}

PluginManager::~PluginManager() {
    while (!sessions.empty())
        stop(sessions.begin()->first);
}

QString PluginManager::setting_key(const plugin_package &package, const QString &key) const {
    return "packages/" + package.id + "/" + key;
}

bool PluginManager::approved(const plugin_package &package) const {
    return !package.digest.isEmpty() && package.error.isEmpty() &&
           approvals.value(setting_key(package, "digest")).toByteArray() == package.digest.toHex();
}

bool PluginManager::has_selected_theme() const {
    const auto id = approvals.value("appearance/theme").toString();
    if (id.isEmpty() || service.safe_mode())
        return false;
    const auto package = std::ranges::find(packages, id, &plugin_package::id);
    return package != packages.end() && approved(*package) && !errors.contains(id) &&
           approvals.value(setting_key(*package, "enabled")).toBool();
}

QSet<QString> PluginManager::grants(const plugin_package &package) const {
    if (!approved(package))
        return {};
    const auto values = approvals.value(setting_key(package, "grants")).toStringList();
    return {values.cbegin(), values.cend()};
}

void PluginManager::refresh() {
    packages =
        foradeck::scan_plugin_packages(profile_directory, approvals.value(external_manifests_key).toStringList());
    QStringList stale;
    for (const auto &[id, session] : sessions) {
        const auto current = std::ranges::find_if(packages, [&](const auto &entry) {
            return entry.id == id && entry.error.isEmpty() && entry.digest == session->package.digest &&
                   entry.manifest_path == session->package.manifest_path;
        });
        if (current == packages.end() && session->runner)
            stale.append(id);
    }
    for (const auto &id : stale)
        stop(id);
    synchronize();
    emit status_changed();
}

void PluginManager::add_external_manifest(const QString &path) {
    if (path.isEmpty() || profile_invalidated || profile_suspended || service.profile_busy())
        return;
    const QFileInfo file(path);
    const auto directory = QFileInfo(file.absolutePath()).canonicalFilePath();
    const auto manifest =
        foradeck::read_plugin_package(directory.isEmpty() ? path : QDir(directory).filePath(file.fileName()));
    if (!manifest.error.isEmpty()) {
        service.notify(manifest.error);
        return;
    }

    auto paths = approvals.value(external_manifests_key).toStringList();
    const auto current = foradeck::scan_plugin_packages(profile_directory, paths);
    if (std::ranges::find(current, manifest.manifest_path, &plugin_package::manifest_path) != current.end())
        return;
    if (std::ranges::find(current, manifest.id, &plugin_package::id) != current.end()) {
        service.notify(message("Duplicate plugin identifier."));
        return;
    }
    paths.append(manifest.manifest_path);
    save_external_manifests(paths);
}

bool PluginManager::save_external_manifests(const QStringList &paths) {
    if (profile_invalidated || profile_suspended || service.profile_busy())
        return false;
    const auto previous = approvals.value(external_manifests_key);
    approvals.setValue(external_manifests_key, paths);
    approvals.sync();
    if (approvals.status() != QSettings::NoError) {
        if (previous.isValid())
            approvals.setValue(external_manifests_key, previous);
        else
            approvals.remove(external_manifests_key);
        service.notify(message("Could not save plugin settings."));
        return false;
    }
    refresh();
    return true;
}

void PluginManager::synchronize() {
    if (!service.is_ready() || service.profile_busy() || profile_invalidated || profile_suspended ||
        service.safe_mode())
        return;
    for (const auto &package : std::as_const(packages)) {
        if (approved(package) && approvals.value(setting_key(package, "enabled")).toBool() &&
            !errors.contains(package.id) && !sessions.contains(package.id) && !attempted_native.contains(package.id))
            start(package);
    }
}

void PluginManager::start(const plugin_package &package) {
    const auto entry = foradeck::verified_plugin_entry(package);
    if (entry.isNull()) {
        errors.insert(package.id, message("Plugin files changed. Review the package before enabling it."));
        emit status_changed();
        return;
    }
    auto session = std::make_shared<Session>();
    session->package = package;
    session->grants = grants(package);
    auto *current = session.get();
    const auto id = package.id;
    const auto active = current->active;

    if (package.kind == plugin_kind::javascript) {
        current->runner = std::make_unique<PluginRunner>();
        connect(current->runner.get(), &PluginRunner::ready, this, [this, current, active] {
            if (*active) {
                current->ready = true;
                emit status_changed();
            }
        });
        connect(current->runner.get(), &PluginRunner::failed, this, [this, id, active](const QString &reason) {
            QTimer::singleShot(0, this, [this, id, active, reason] {
                if (!*active)
                    return;
                errors.insert(id, reason);
                stop(id);
            });
        });
        connect(current->runner.get(), &PluginRunner::message, this,
                [this, id, current, active](const QJsonObject &frame) {
                    const auto request_id = frame.value("id").toString();
                    const auto method = frame.value("method").toString();
                    if (!*active || request_id.isEmpty() || request_id.size() > 64 || method.isEmpty() ||
                        method.size() > 128 || !frame.value("params").isObject() || current->pending.size() >= 32 ||
                        current->pending.contains(request_id)) {
                        if (*active)
                            QTimer::singleShot(0, this, [this, id, active] {
                                if (*active) {
                                    errors.insert(id, message("Invalid plugin request."));
                                    stop(id);
                                }
                            });
                        return;
                    }
                    current->pending.insert(request_id);
                    request(id, method, frame.value("params").toObject(),
                            [current, active, request_id](const QJsonObject &reply) {
                                if (!*active)
                                    return;
                                current->pending.remove(request_id);
                                auto payload = reply;
                                payload.insert("id", request_id);
                                current->runner->send(payload);
                            });
                });
        sessions.emplace(id, session);
        if (!current->runner->start(entry)) {
            errors.insert(id, message("Could not start the isolated JavaScript plugin."));
            stop(id);
        }
        emit status_changed();
        return;
    }

    attempted_native.insert(id);
    const auto library = verified_native_image(profile_directory, package, entry);
    if (library.isEmpty()) {
        errors.insert(id, message("Could not prepare the verified native plugin."));
        emit status_changed();
        return;
    }
    current->native_loader = std::make_unique<QPluginLoader>(library);
    current->native_loader->setLoadHints(QLibrary::PreventUnloadHint);
    const auto metadata = current->native_loader->metaData();
    if (metadata.value("IID").toString() != QLatin1String(FORADECK_PLUGIN_V1_IID)) {
        errors.insert(id, message("This native plugin has an incompatible interface."));
        emit status_changed();
        return;
    }
    current->native = qobject_cast<PluginV1 *>(current->native_loader->instance());
    if (!current->native) {
        errors.insert(id, current->native_loader->errorString());
        emit status_changed();
        return;
    }
    for (const auto &collection : collections)
        for (const auto &capability : capabilities)
            current->grants.insert(collection + "." + capability.first);
    current->native_host = std::make_unique<NativeHost>(
        [this, id, active](const QString &method, const QJsonObject &params, Completion reply) {
            if (!*active)
                reply(error_reply("not_ready"));
            else
                request(id, method, params, std::move(reply));
        });
    sessions.emplace(id, session);
    ++current->native_dispatch_depth;
    const auto unwind = qScopeGuard([&] {
        if (--current->native_dispatch_depth == 0 && current->native_stop_pending)
            stop_native(*current);
    });
    try {
        current->native->start(*current->native_host);
        current->ready = *active;
    } catch (...) {
        errors.insert(id, message("The native plugin failed to start."));
        stop(id);
    }
    emit status_changed();
}

void PluginManager::stop(const QString &id) {
    const auto position = sessions.find(id);
    if (position == sessions.end())
        return;
    auto session = std::move(position->second);
    sessions.erase(position);
    *session->active = false;
    catalog.cancel_inactive();
    if (session->runner)
        session->runner->stop();
    if (session->native)
        stop_native(*session);
    presentation.remove(session->package.id);
    emit status_changed();
}

void PluginManager::stop_native(Session &session) {
    session.native_host->disconnect();
    if (session.native_dispatch_depth > 0) {
        session.native_stop_pending = true;
        return;
    }
    session.native_stop_pending = false;
    try {
        session.native->stop();
    } catch (...) {
        errors.insert(session.package.id, message("The native plugin failed to stop."));
    }
}

void PluginManager::send_event(std::shared_ptr<Session> session, const QString &event, const QJsonObject &data) {
    if (!*session->active || profile_suspended || profile_invalidated)
        return;
    if (session->runner && session->ready)
        session->runner->send({{"event", event}, {"data", data}});
    if (session->native_host && session->ready) {
        ++session->native_dispatch_depth;
        const auto unwind = qScopeGuard([&] {
            if (--session->native_dispatch_depth == 0 && session->native_stop_pending)
                stop_native(*session);
        });
        try {
            session->native_host->deliver(event, data);
        } catch (...) {
            const auto id = session->package.id;
            QTimer::singleShot(0, this, [this, id, active = session->active] {
                if (*active) {
                    errors.insert(id, message("The native plugin event handler failed."));
                    stop(id);
                }
            });
        }
    }
}

void PluginManager::request(const QString &id, const QString &method, const QJsonObject &params, Completion complete) {
    const auto position = sessions.find(id);
    if (position == sessions.end() || profile_invalidated || profile_suspended) {
        complete(error_reply("not_ready"));
        return;
    }
    auto &session = *position->second;
    if (method.startsWith("ui.")) {
        const auto result = presentation.publish(id, method, params);
        complete(result);
        return;
    }
    if (session.runner && method.contains(".propose")) {
        if (session.interaction.hasExpired()) {
            complete(error_reply("interaction_required"));
            return;
        }
        session.interaction = QDeadlineTimer();
    }
    catalog.call(method, params, session.grants, session.active, std::move(complete),
                 session.package.name + " (" + session.package.id + ")");
}

void PluginManager::set_enabled(const QString &id, const bool enabled) {
    const auto index = std::ranges::find(packages, id, &plugin_package::id);
    if (index == packages.end() || !index->error.isEmpty() || profile_invalidated || profile_suspended)
        return;
    const auto package = *index;
    if (enabled && !approved(package)) {
        if (package.kind == plugin_kind::native) {
            QMessageBox consent(QMessageBox::Warning, message("Trust native plugin"),
                                message("Enable %1 only if you trust its author. Its code runs with access to your "
                                        "profile, files and system, using Fora.Deck's permissions.")
                                    .arg(package.name),
                                QMessageBox::Yes | QMessageBox::Cancel, &window);
            consent.setTextFormat(Qt::PlainText);
            consent.setDefaultButton(QMessageBox::Cancel);
            consent.setEscapeButton(QMessageBox::Cancel);
            if (consent.exec() != QMessageBox::Yes || profile_invalidated || profile_suspended) {
                emit status_changed();
                return;
            }
        }
        approvals.remove(setting_key(package, "grants"));
        approvals.setValue(setting_key(package, "digest"), package.digest.toHex());
    }
    approvals.setValue(setting_key(package, "enabled"), enabled);
    if (package.kind == plugin_kind::javascript && !enabled)
        stop(id);
    approvals.sync();
    if (approvals.status() != QSettings::NoError) {
        errors.insert(id, message("Could not save plugin settings. Check the settings again after restarting."));
        emit status_changed();
        return;
    }
    errors.remove(id);
    if (package.kind == plugin_kind::javascript) {
        if (enabled)
            synchronize();
    } else {
        attempted_native.insert(id);
    }
    emit status_changed();
}

void PluginManager::set_grant(const QString &id, const QString &capability, const bool granted) {
    const auto entry = std::ranges::find(packages, id, &plugin_package::id);
    if (entry == packages.end() || !approved(*entry) || entry->kind != plugin_kind::javascript || profile_invalidated ||
        profile_suspended)
        return;
    const auto package = *entry;
    auto values = grants(package);
    if (granted)
        values.insert(capability);
    else
        values.remove(capability);
    stop(id);
    approvals.setValue(setting_key(package, "grants"), QStringList(values.cbegin(), values.cend()));
    approvals.sync();
    if (approvals.status() != QSettings::NoError)
        errors.insert(id, message("Could not save plugin permissions. Check the settings again after restarting."));
    synchronize();
    emit status_changed();
}

void PluginManager::update_presentation() {
    presentation.choose_theme(approvals.value("appearance/theme").toString());
    for (const auto &region : presentation.regions())
        presentation.choose_region(region, approvals.value("appearance/regions/" + region).toString());
}

QWidget *PluginManager::create_page(const QVariantMap &legacy_context, QWidget *parent) {
    auto *page = new QWidget(parent);
    page->setObjectName("plugins_page");
    auto *layout = new QVBoxLayout(page);
    auto *heading = plain_label(message("Plugins"), page);
    heading->setProperty("heading", true);
    layout->addWidget(heading);
    auto *reload = new QPushButton(message("Refresh plugins"), page);
    reload->setObjectName("refresh_plugins");
    auto *add = new QPushButton(message("Add plugin manifest…"), page);
    add->setObjectName("add_plugin_manifest");
    auto *actions = new QHBoxLayout;
    actions->addWidget(add);
    actions->addWidget(reload);
    actions->addStretch();
    layout->addLayout(actions);
    connect(reload, &QPushButton::clicked, this, &PluginManager::refresh);
    connect(add, &QPushButton::clicked, this, [this, page] {
        const auto path =
            QFileDialog::getOpenFileName(page, message("Select a plugin manifest"), {}, message("JSON files (*.json)"));
        add_external_manifest(path);
    });
    if (service.safe_mode())
        layout->addWidget(plain_label(message("Safe mode skips all plugins. You can disable modules here."), page));
    auto *list = new QListWidget(page);
    list->setObjectName("plugin_list");
    list->setProperty("rounded_surface", true);
    list->setMaximumHeight(180);
    list->setAccessibleName(message("Installed plugins"));
    layout->addWidget(list);
    auto *details_area = new QScrollArea(page);
    details_area->setObjectName("plugin_details");
    details_area->setProperty("rounded_surface", true);
    details_area->setWidgetResizable(true);
    layout->addWidget(details_area, 1);
    auto legacy_files = legacy_context.value("available_plugins").toStringList();
    const auto enabled_legacy = service.settings.value("plugins/enabled").toStringList();
    for (const auto &id : enabled_legacy)
        if (!legacy_files.contains(id))
            legacy_files.append(id);
    const auto legacy_metadata = legacy_context.value("plugin_metadata").toMap();
    const auto legacy_errors = legacy_context.value("plugin_errors").toMap();

    const auto show_details = [=, this] {
        // A click can rebuild this page. Defer destruction until the current signal unwinds.
        if (auto *old = details_area->takeWidget())
            old->deleteLater();
        auto *details = new QWidget;
        details_area->setWidget(details);
        auto *content = new QVBoxLayout(details);
        const auto *selected = list->currentItem();
        if (selected) {
            const auto id = selected->data(Qt::UserRole).toString();
            if (selected->data(Qt::UserRole + 1).toBool()) {
                auto *enabled = new QCheckBox(message("Enable after restart"), details);
                enabled->setChecked(service.settings.value("plugins/enabled").toStringList().contains(id));
                content->addWidget(enabled);
                content->addWidget(plain_label(message("Original C++ UI module: no isolation")));
                content->addWidget(
                    plain_label(message("Trusted native interface module. It runs with Fora.Deck's permissions.")));
                if (const auto error = legacy_errors.value(id).toString(); !error.isEmpty())
                    content->addWidget(plain_label(error));
                connect(enabled, &QCheckBox::toggled, this, [this, id, enabled](const bool value) {
                    if (value) {
                        QMessageBox consent(QMessageBox::Warning, message("Trust native plugin"),
                                            message("Enable %1 only if you trust its author. It can access your "
                                                    "profile, files and system.")
                                                .arg(id),
                                            QMessageBox::Yes | QMessageBox::Cancel, &window);
                        consent.setTextFormat(Qt::PlainText);
                        consent.setDefaultButton(QMessageBox::Cancel);
                        if (consent.exec() != QMessageBox::Yes) {
                            const QSignalBlocker blocker(enabled);
                            enabled->setChecked(false);
                            return;
                        }
                    }
                    auto keys = service.settings.value("plugins/enabled").toStringList();
                    if (!value)
                        keys.removeAll(id);
                    else if (!keys.contains(id))
                        keys.append(id);
                    service.settings.setValue("plugins/enabled", keys);
                    service.settings.sync();
                    if (service.settings.status() != QSettings::NoError)
                        service.notify(message("Could not save plugin settings."));
                });
            } else {
                const auto row = selected->data(Qt::UserRole + 2).toInt();
                if (row >= 0 && row < packages.size()) {
                    const auto &package = packages.at(row);
                    const bool native = package.kind == plugin_kind::native;
                    const bool enabled = approved(package) && approvals.value(setting_key(package, "enabled")).toBool();
                    const bool running = sessions.contains(id);
                    const auto current_error = package.error.isEmpty() ? errors.value(id) : package.error;
                    if (package.error.isEmpty() || native)
                        content->addWidget(plain_label(trust_label(package.kind)));
                    if (!package.version.isEmpty())
                        content->addWidget(plain_label(message("Version %1").arg(package.version)));
                    const auto path = package.manifest_path;
                    if (approvals.value(external_manifests_key).toStringList().contains(path)) {
                        auto *location = plain_label(QDir::toNativeSeparators(path));
                        location->setTextInteractionFlags(Qt::TextSelectableByMouse);
                        content->addWidget(location);
                        auto *remove = new QPushButton(message("Remove manifest from list"), details);
                        remove->setObjectName("remove_plugin_manifest");
                        remove->setEnabled(!profile_invalidated);
                        connect(remove, &QPushButton::clicked, this, [this, path] {
                            const bool running_native = std::ranges::any_of(sessions, [&](const auto &entry) {
                                const auto &active = entry.second->package;
                                return active.kind == plugin_kind::native && active.manifest_path == path;
                            });
                            auto paths = approvals.value(external_manifests_key).toStringList();
                            if (paths.removeAll(path) && save_external_manifests(paths) && running_native)
                                service.notify(message("Restart to apply the change."));
                        });
                        content->addWidget(remove, 0, Qt::AlignLeft);
                    }
                    auto *toggle =
                        new QCheckBox(native ? message("Enable after restart") : message("Enabled"), details);
                    toggle->setChecked(enabled);
                    toggle->setEnabled(!profile_invalidated && package.error.isEmpty() &&
                                       (!service.safe_mode() || enabled));
                    connect(toggle, &QCheckBox::toggled, this, [this, id](bool value) { set_enabled(id, value); });
                    content->addWidget(toggle);
                    if (enabled && running)
                        content->addWidget(plain_label(message("Running")));
                    if (native && enabled != running)
                        content->addWidget(plain_label(message("Restart to apply the change.")));
                    if (!current_error.isEmpty())
                        content->addWidget(plain_label(current_error));
                    if (!native && approved(package)) {
                        const auto permissions = grants(package);
                        for (const auto &collection : collections) {
                            auto *category = plain_label(collection_name(collection));
                            category->setProperty("subheading", true);
                            content->addWidget(category);
                            for (const auto &capability : capabilities) {
                                if ((collection == "catalog.tags" &&
                                     (capability.first == "readSensitive" || capability.first == "changeTargets")) ||
                                    (collection == "catalog.savedFilters" && capability.first == "changeTargets"))
                                    continue;
                                const auto key = collection + "." + capability.first;
                                auto *control = new QCheckBox(message(capability.second), details);
                                control->setChecked(permissions.contains(key));
                                control->setEnabled(!profile_invalidated);
                                connect(control, &QCheckBox::toggled, this,
                                        [this, id, key](bool value) { set_grant(id, key, value); });
                                content->addWidget(control);
                            }
                        }
                    }
                    if (auto *panel = presentation.create_panel(id, details))
                        content->addWidget(panel);
                }
            }
        } else {
            content->addWidget(
                plain_label(message("Add a plugin manifest or place a package in the profile's addons folder.")));
        }

        auto *appearance = new QFormLayout;
        const auto choice = [&](const QString &label, const QString &setting, const QStringList &providers) {
            if (providers.isEmpty())
                return;
            auto *selector = new QComboBox(details);
            selector->setAccessibleName(label);
            selector->addItem(message("Built-in"), QString{});
            for (const auto &provider : providers)
                selector->addItem(provider, provider);
            selector->setCurrentIndex(qMax(0, selector->findData(approvals.value(setting))));
            connect(selector, &QComboBox::activated, this, [this, selector, setting](int) {
                approvals.setValue(setting, selector->currentData());
                approvals.sync();
                update_presentation();
            });
            appearance->addRow(label, selector);
        };
        choice(message("Plugin theme"), "appearance/theme", presentation.themes());
        for (const auto &region : presentation.regions())
            choice(region, "appearance/regions/" + region, presentation.providers(region));
        content->addLayout(appearance);
        content->addStretch();
    };
    connect(list, &QListWidget::currentRowChanged, page, show_details);
    const auto update_list = [=, this] {
        add->setEnabled(!profile_invalidated && !profile_suspended && !service.profile_busy());
        const auto selected = list->currentItem() ? list->currentItem()->data(Qt::UserRole + 3).toString() : QString{};
        const auto legacy_selected = list->currentItem() && list->currentItem()->data(Qt::UserRole + 1).toBool();
        const QSignalBlocker block(list);
        list->clear();
        int selected_row = 0;
        for (qsizetype row = 0; row < packages.size(); ++row) {
            const auto &entry = packages.at(row);
            const QFileInfo manifest(entry.manifest_path);
            const auto fallback =
                manifest.fileName() == "manifest.json" ? manifest.dir().dirName() : manifest.fileName();
            const auto title = entry.name.isEmpty() ? fallback : entry.name;
            const auto kind_label = entry.error.isEmpty() || entry.kind == plugin_kind::native
                                        ? trust_label(entry.kind)
                                        : message("Invalid or unavailable package");
            auto *item = new QListWidgetItem(title + QStringLiteral("  ·  ") + kind_label, list);
            item->setData(Qt::UserRole, entry.id);
            item->setData(Qt::UserRole + 1, false);
            item->setData(Qt::UserRole + 2, row);
            item->setData(Qt::UserRole + 3, entry.manifest_path);
            if (entry.manifest_path == selected && !legacy_selected)
                selected_row = list->count() - 1;
        }
        for (const auto &id : legacy_files) {
            const auto metadata = legacy_metadata.value(id).toMap();
            const auto title = metadata.value("name", metadata.value("Name")).toString().left(120);
            auto *item = new QListWidgetItem((title.isEmpty() ? id : title) + QStringLiteral("  ·  ") +
                                                 message("Original C++ UI module: no isolation"),
                                             list);
            item->setData(Qt::UserRole, id);
            item->setData(Qt::UserRole + 1, true);
            item->setData(Qt::UserRole + 3, id);
            if (id == selected && legacy_selected)
                selected_row = list->count() - 1;
        }
        if (list->count())
            list->setCurrentRow(selected_row);
        show_details();
    };
    connect(this, &PluginManager::status_changed, page, update_list, Qt::QueuedConnection);
    connect(&service, &DesktopService::profile_state_changed, add,
            [this, add] { add->setEnabled(!profile_invalidated && !profile_suspended && !service.profile_busy()); });
    connect(&presentation, &PluginPresentation::changed, page, [this] { update_presentation(); }, Qt::QueuedConnection);
    update_list();
    presentation.apply_palette(page);
    return page;
}
