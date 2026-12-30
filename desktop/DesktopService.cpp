#include <algorithm>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QGuiApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMimeDatabase>
#include <QProcess>
#include <QSaveFile>
#include <QStorageInfo>
#include <QtConcurrent/QtConcurrentRun>
#include <QUrl>
#include <tuple>

#include "ApplicationPaths.h"
#include "attachments.h"
#include "ContentModels.h"
#include "Database.h"
#include "DesktopService.h"
#include "FileQuery.h"
#include "GithubTokenStore.h"
#include "LaunchArguments.h"
#include "localization.h"
#include "Manager.h"
#include "PathHelpers.h"
#include "PlatformIntegration.h"
#include "ProfileBackup.h"
#include "ProfileSchema.h"
#include "ProfileSettings.h"
#include "service_settings.h"
#include "system_monitor.h"
#include "workspace_automation.h"

namespace {
bool automatic_removals(const QSettings &settings) {
    const auto value = settings.value("sources/confirm_removal", true);
    if (!value.isValid() || value.isNull())
        return false;
    const auto flag = value.toString().trimmed();
    return flag == "0" || flag.compare("false", Qt::CaseInsensitive) == 0;
}

bool same_filter(const saved_filter &left, const saved_filter &right) {
    return std::tie(left.id, left.name, left.query, left.section, left.tag, left.sort_mode, left.sort_order,
                    left.collection) == std::tie(right.id, right.name, right.query, right.section, right.tag,
                                                 right.sort_mode, right.sort_order, right.collection);
}

bool current_collection(const catalog_snapshot &catalog, const saved_filter &expected) {
    const auto item = std::ranges::find(catalog.filters, expected.id, &saved_filter::id);
    return expected.collection && item != catalog.filters.cend() && same_filter(*item, expected);
}

QString stale_collection() {
    return QCoreApplication::translate("Fora.Deck",
                                       "This smart folder changed. Reopen it in My files → Smart folders.");
}

catalog_write_check check_collection(const saved_filter &original) {
    // Validate the editor's snapshot in the same transaction as the write, including queued changes.
    catalog_write_check check;
    check.validate = [original](const catalog_snapshot &current) {
        if (!current_collection(current, original))
            throw std::invalid_argument(stale_collection().toStdString());
    };
    return check;
}

void change_collection(Manager &manager, qint64 id, auto change) {
    const auto &filters = manager.catalog.filters;
    const auto found = std::ranges::find(filters, id, &saved_filter::id);
    if (found == filters.cend() || !found->collection)
        throw std::invalid_argument(stale_collection().toStdString());
    auto updated = *found;
    change(*updated.collection);
    if (updated.collection != found->collection)
        manager.save_filter(updated, check_collection(*found));
}
}

DesktopService::DesktopService(QObject *const parent, const QString &profile_path, const QString &database_path,
                               std::unique_ptr<WorkspaceCoordinator> coordinator, desktop_environment environment)
    : QObject(parent), worker(new Manager(database_path, request_sequence, environment.process_sampler)),
      launch_application(std::move(environment.launcher)), file_handler(environment.file_handler),
      search_backdrop(std::move(environment.search_backdrop)), model(this), filter(this),
      settings(
          (profile_path.isEmpty() ? QFileInfo(path_text(Database::get_database_path())).absolutePath() : profile_path) +
              "/settings.ini",
          QSettings::IniFormat) {
    // Detect existing profiles before the worker opens a new database or the UI writes defaults.
    if (!settings.contains("onboarding/completed") &&
        (QFileInfo(settings.fileName()).isFile() || (!database_path.isEmpty() && QFileInfo(database_path).isFile())))
        settings.setValue("onboarding/completed", true);
    connect(GithubTokenStore::for_profile(settings, *this), &GithubTokenStore::failed, this, &DesktopService::notify);
    files = new FileManager(QFileInfo(settings.fileName()).absolutePath(), settings.value("files/saved").toStringList(),
                            this, settings.value("files/saved_volumes").toMap());
    connect(files->models(), &ContentModels::changed, this, [this] {
        // Only a published selection supersedes the former settings entry.
        if (settings.contains("content/speech_model") &&
            settings.value("content/speech_model").toString() != files->models()->external_speech()) {
            settings.remove("content/speech_model");
            if (!profile_settings::sync(settings))
                notify(QCoreApplication::translate("Fora.Deck", "Could not save the settings file."));
        }
    });
    attachments = new AttachmentSet(*this);
    files->restore_metadata(settings.value("files/metadata").toMap());
    connect(files, &FileManager::metadata_changed, this, [this] {
        if (searching_files())
            refresh_tag_filter();
        settings.setValue("files/metadata", files->metadata_values());
        if (!profile_settings::sync(settings))
            notify(QCoreApplication::translate("Fora.Deck", "Could not save the settings file."));
    });
    connect(files, &FileManager::error, this, &DesktopService::notify);
    connect(files, &FileManager::busy_changed, this, [this] {
        emit profile_state_changed();
        if (profile_busy())
            return;
        if (pending_scenario_id && !scenario_check_requests.contains(pending_scenario_id))
            check_scenario(pending_scenario_id, true);
        else if (scenario_status == operation_state::loading && step_states.value(step_index) == "waiting_files")
            scenario_timer.start(0);
    });
    connect(files, &FileManager::configuration_changed, this, [this] {
        if (!files->is_enabled() && !files->moving_indexes())
            set_searching_files(false);
    });
    connect(files, &FileManager::saved_paths_changed, this, [this](const QStringList &paths) {
        if (restart_pending)
            return;
        settings.setValue("files/saved", paths);
        auto bindings = files->saved_volume_bindings();
#ifdef Q_OS_LINUX
        // Check a device without a UUID while the app runs, but never persist a boot ID in a portable profile.
        bindings.removeIf([](auto it) { return it.value().toStringList().value(1).startsWith("session:"); });
#endif
        settings.setValue("files/saved_volumes", bindings);
        settings.setValue("files/metadata", files->metadata_values());
        if (!profile_settings::sync(settings))
            notify(QCoreApplication::translate("Fora.Deck", "Could not save the settings file."));
    });
    connect(files, &FileManager::content_pause_changed, this, [this](bool paused) {
        settings.setValue("content/paused", paused);
        if (!profile_settings::sync(settings))
            notify(QCoreApplication::translate("Fora.Deck", "Could not save the settings file."));
    });
    auto *activity = new QTimer(this);
    activity->setInterval(3000);
    const bool native_sampling = environment.process_sampler == &Heartbeat::sample_processes;
    const auto refresh_activity = [this, activity, native_sampling] {
        const auto games = settings.value("content/games").toStringList();
        const bool monitor = files->is_enabled();
        if (monitor && native_sampling && !activity->isActive())
            activity->start();
        else if (!monitor)
            activity->stop();
        bool running = false;
        for (const auto &id : games)
            if (const auto *app = model.find(id.toLongLong()); app && app->running) {
                running = true;
                break;
            }
        set_discovery_game_active(running || std::ranges::any_of(snapshot.applications, [](const auto &app) {
                                      return app.running && Application::target_kind(app) == "steam";
                                  }));
        bool waiting = false;
#ifdef Q_OS_WIN
        waiting = monitor && native_sampling && settings.value("content/policy").toString() == "idle" &&
                  !desktop_platform::idle_for_indexing();
#endif
        files->set_background_pause(monitor && running, waiting, game_active);
    };
    connect(activity, &QTimer::timeout, this, refresh_activity);
    // Permission changes take effect immediately. Only timer ticks count as new load measurements.
    connect(activity, &QTimer::timeout, this, [this] {
        if (sampling_index_load || !files->needs_sample() || restart_required())
            return;
        sampling_index_load = true;
        const auto deliver = [this](processing_budget::reading sample) {
            sampling_index_load = false;
            if (restart_required() || !files->is_enabled())
                return;
#ifdef Q_OS_WIN
            sample.idle = desktop_platform::idle_for_indexing();
#else
            // Outside Windows we can detect spare capacity but cannot infer keyboard inactivity.
            sample.idle = sample.cpu >= 0 && sample.own_cpu >= 0 && sample.cpu - sample.own_cpu < 5;
#endif
            files->sample_processing(std::move(sample));
        };
        SystemMonitor::for_service(*this).sample_processing(files->processing_children(), deliver);
    });
    connect(files, &FileManager::configuration_changed, this, refresh_activity);
    connect(this, &DesktopService::processes_sampled, this, refresh_activity);
    QTimer::singleShot(0, this, &DesktopService::apply_file_settings);
    startup_inventory_pending = settings.value("onboarding/completed", false).toBool();
    updates.set_channel(settings.value("updates/channel", "stable").toString());
    connect(&updates, &UpdateChecker::channel_changed, this,
            [this] { settings.setValue("updates/channel", updates.channel()); });
    if (coordinator) {
        workspaces = std::move(coordinator);
    } else {
        if (!environment.window_backend)
            environment.window_backend = make_workspace_window_backend(QGuiApplication::platformName());
        workspaces = std::make_unique<WorkspaceCoordinator>(
            std::move(environment.window_backend),
            [this](const app_record &app, const QString &selected, const bool fresh, const quint64 generation,
                   const WorkspaceCoordinator::launch_token &token,
                   const std::optional<workspace_browser_set> &browser_set) {
                if (!is_ready() || launching.contains(app.id))
                    return quint64{0};
                launching.insert(app.id);
                const auto request = enqueue(
                    "workspace_launch",
                    [id = app.id, context = launch_context{launch_origin::workspace, generation, app.configuration_id},
                     token, profile = selected, browser_set, check = workspaces->readiness_guard(),
                     digest = app.approved_desktop_digest, launcher = launch_application,
                     mode = fresh && Application::file_target(app)
                                ? Application::launch_mode::new_instance
                                : Application::launch_mode::launch](Manager &manager) {
                        const auto launch = [&](const app_record &record,
                                                const Application::launch_mode effective_mode) {
                            if (check && (!check() || token->load() != context.generation))
                                throw std::runtime_error(
                                    QCoreApplication::translate("Automation",
                                                                "Readiness was lost. The application was not launched.")
                                        .toStdString());
                            if (digest.isEmpty())
                                return launcher(record, effective_mode);
                            auto approved = record;
                            approved.approved_desktop_digest = digest;
                            return launcher(approved, effective_mode);
                        };
                        manager.launch_record(id, mode, context, token, launch, profile, browser_set);
                    },
                    operation_error_source::platform);
                workspace_launches.insert(request, app.id);
                return request;
            },
            desktop_platform::open_url);
#ifdef Q_OS_WIN
        workspaces->set_condition_probe(inspect_workspace_condition);
#endif
    }
    monitor_workspace_permissions(*this);
    qRegisterMetaType<launch_context>();
    qRegisterMetaType<QVector<app_record>>();
    qRegisterMetaType<QVector<discovery_issue>>();
    qRegisterMetaType<operation_state>();
    qRegisterMetaType<operation_error_source>();
    qRegisterMetaType<operation_error>();
    qRegisterMetaType<operation_result>();
    qRegisterMetaType<profile_manifest>();
    qRegisterMetaType<QVector<path_relocation>>();
    connect(this, &DesktopService::catalog_changed, this, &DesktopService::sync_target_hotkeys);
    connect(this, &DesktopService::catalog_changed, this,
            [this] { launch_failures.removeIf([this](auto entry) { return !model.find(entry.key()); }); });
    connect(this, &DesktopService::appearance_changed, this, &DesktopService::sync_target_hotkeys);
    connect(this, &DesktopService::appearance_changed, this, &DesktopService::sync_process_monitoring);
    connect(this, &DesktopService::operation_changed, this, [this](const operation_result &result) {
        if (!pending_shortcut_request || result.id != pending_shortcut_request ||
            result.state == operation_state::loading)
            return;
        if (result.state != operation_state::completed) {
            // Keep the old OS registration until persistence succeeds, so rollback cannot lose it.
            target_hotkeys[pending_shortcut_key] = std::move(previous_target_hotkey);
            if (!previous_target_shortcut_error.isEmpty()) {
                registered_target_shortcuts.remove(pending_shortcut_key);
                refused_target_shortcuts.insert(pending_shortcut_key, previous_refused_target_shortcut.isEmpty()
                                                                          ? previous_target_shortcut
                                                                          : previous_refused_target_shortcut);
                target_shortcut_errors.insert(pending_shortcut_key, previous_target_shortcut_error);
                notify(previous_target_shortcut_error);
            } else if (previous_target_shortcut.isEmpty())
                registered_target_shortcuts.remove(pending_shortcut_key);
            else
                registered_target_shortcuts.insert(pending_shortcut_key, previous_target_shortcut);
        }
        previous_target_hotkey.reset();
        previous_target_shortcut_error.clear();
        previous_refused_target_shortcut = {};
        pending_shortcut_request = 0;
        pending_shortcut_key.clear();
        sync_target_hotkeys();
        emit target_shortcuts_changed();
    });
    library_request_id = begin_operation("library");
    worker->known_volume_roots = settings.value("availability/volume_roots").toStringList();
    worker->steam_roots = std::move(environment.steam_roots);
    worker->verified_locations = settings.value("availability/verified_locations").toMap();
    filter.setSourceModel(&model);
    launch_profile_pool.setMaxThreadCount(1);
    launch_profile_pool.setExpiryTimeout(5000);
    connect(this, &DesktopService::catalog_changed, this, &DesktopService::warm_launch_profiles);
    discovery_pool.setMaxThreadCount(1);
    discovery_pool.setExpiryTimeout(5000);
    sync_process_monitoring();
    worker->moveToThread(&worker_thread);
    connect(worker, &Manager::volumes_observed, this, [this](const QStringList &roots) {
        if (!profile_busy() && !restart_pending)
            settings.setValue("availability/volume_roots", roots);
    });
    connect(worker, &Manager::locations_observed, this, [this](const QVariantMap &locations) {
        if (!profile_busy() && !restart_pending)
            settings.setValue("availability/verified_locations", locations);
    });
    connect(this, &DesktopService::library_open_requested, worker, &Manager::initialize, Qt::QueuedConnection);
    connect(this, &DesktopService::library_restore_requested, worker, &Manager::restore, Qt::QueuedConnection);
    connect(&worker_thread, &QThread::started, worker,
            [worker = worker, id = library_request_id] { worker->initialize(id); });
    connect(&worker_thread, &QThread::finished, worker, &QObject::deleteLater);
    connect(worker, &Manager::location_changed, this, [this](const QString &path) { library_file = path; });
    connect(worker, &Manager::schema_changed, this, [this](const int version) { current_schema_version = version; });
    connect(worker, &Manager::first_run_loaded, this, [this](bool value) { first_run = value; });
    connect(worker, &Manager::profile_inspected, this, &DesktopService::profile_preview_ready);
    connect(worker, &Manager::paths_inspected, this, &DesktopService::paths_preview_ready);
    connect(worker, &Manager::profile_replaced, this, [this](const QString &recovery, const bool previous_autostart) {
        restart_pending = true;
        files->configure(file_search_mode::off);
        settings.sync();
        QString failure;
        const auto restored_autostart = settings.value("behavior/autostart", false).toBool();
        if (restored_autostart != previous_autostart && !desktop_platform::set_autostart(restored_autostart, failure)) {
            const auto id = begin_operation("autostart");
            publish_result({id,
                            "autostart",
                            operation_state::error,
                            {QCoreApplication::translate(
                                 "Fora.Deck", "The profile was restored, but autostart could not be updated."),
                             failure, operation_error_source::platform}});
        } else {
            settings.remove("profile/autostart_pending");
            settings.sync();
        }
        emit profile_state_changed();
        notify(QCoreApplication::translate(
                   "Fora.Deck", "Profile restored. Restart Fora.Deck to apply all settings. Previous profile: %1")
                   .arg(recovery));
    });
    connect(worker, &Manager::result, this, &DesktopService::publish_result);
    connect(worker, &Manager::notification, this, &DesktopService::message);
    connect(worker, &Manager::discovery_dismissed, this, [this](const QStringList &dismissed) {
        last_removal_exclusions.clear();
        if (dismissed.isEmpty() || profile_busy() || restart_pending)
            return;
        auto targets = settings.value("sources/dismissed_targets").toStringList();
        for (const auto &target : dismissed)
            if (!targets.contains(target)) {
                targets.append(target);
                last_removal_exclusions.append(target);
            }
        if (last_removal_exclusions.isEmpty())
            return;
        settings.setValue("sources/dismissed_targets", targets);
        if (!profile_settings::sync(settings))
            notify(QCoreApplication::translate("Fora.Deck", "Could not save discovery exclusions."));
    });
    connect(worker, &Manager::applications_discovered, this, &DesktopService::applications_discovered);
    connect(worker, &Manager::background_discovery_applied, this,
            [this](qsizetype updated, qsizetype removed) { discovery_inbox.library_changed(updated, removed); });
    connect(worker, &Manager::discovery_report_ready, this, [this](const QString &report) {
        scan_report = report;
        emit discovery_report_changed();
    });
    connect(worker, &Manager::preview_ready, this,
            [this](const quint64 id, const QVector<app_record> &records, const QVector<discovery_issue> &issues) {
                if (id != discovery_request_id)
                    return;
                if (discovery_cancelled->requested.load()) {
                    publish_result({id, preview_operation, operation_state::cancelled, {}});
                    return;
                }
                present_catalog_preview(records, issues);
            });
    connect(worker, &Manager::inventory_ready, this,
            [this](const quint64 id, const QVector<app_record> &records, const QVector<app_record> &removed,
                   const QVector<app_record> &cleanup, const QVector<discovery_issue> &issues,
                   const QVector<path_relocation> &updates) {
                if (id != discovery_request_id || !is_discovering())
                    return;
                if (discovery_cancelled->requested.load()) {
                    scan_report = discovery_details(
                        QCoreApplication::translate("Fora.Deck", "Scan cancelled; changes were not saved."), issues);
                    emit discovery_report_changed();
                    publish_result({id, preview_operation, operation_state::cancelled, {}});
                    return;
                }
                if (discovery_cancelled->additions_only) {
                    // A client scan only offers new cards. Even unattended cleanup and metadata refresh stay local.
                    missing_records.clear();
                    pending_inventory = inventory_choices{};
                } else {
                    missing_records = removed;
                    pending_inventory = inventory_choices{records, {}, cleanup, updates};
                }
                present_catalog_preview(records, issues);
            });
    connect(worker, &Manager::undo_changed, this, [this](const bool available, const bool background) {
        undo_available = available;
        // Keep the command available immediately, even when its banner must wait for the game to finish.
        const bool deferred = background || (game_active && discovery_watch);
        discovery_inbox.defer_undo(available && deferred);
        emit undo_removal_changed();
        if (available && !deferred)
            emit discovery_notice(0, 0, true);
    });
    connect(worker, &Manager::resolved, this, &DesktopService::application_resolved);
    connect(worker, &Manager::application_saved, this, &DesktopService::application_saved);
    connect(worker, &Manager::workspace_saved, this, &DesktopService::workspace_saved);
    connect(worker, &Manager::scenario_saved, this, &DesktopService::scenario_saved);
    connect(worker, &Manager::tag_renamed, this, [this](const QString &old_name, const QString &new_name) {
        if (old_name.isEmpty())
            return;
        auto styles = settings.value("appearance/tags").toMap();
        const auto style = styles.take(tag_name_key(old_name));
        if (style.isValid()) {
            if (!new_name.isEmpty())
                styles.insert(tag_name_key(new_name), style);
            settings.setValue("appearance/tags", styles);
        }
        // A metadata refresh must not temporarily drop the folder and exclusion rules of an active search.
        auto renamed_tags = current_tags;
        auto query = searching_files() && collection_options().expressions
                         ? search_query::rewrite_file_tag(filter.text(), old_name, new_name)
                         : search_query::rewrite_tag(filter.text(), old_name, new_name);
        if (!search_query::is_path(filter.text()) && search_query::is_path(query))
            query.clear();
        if (active_folder) {
            active_folder->query = query;
            if (tag_name_key(active_folder->tag) == tag_name_key(old_name))
                active_folder->tag = new_name;
        }
        files->rename_tag(old_name, new_name);
        filter.set_query(query);
        for (auto &tag : renamed_tags)
            if (tag_name_key(tag) == tag_name_key(old_name))
                tag = new_name;
        renamed_tags.removeAll(QString{});
        if (renamed_tags != current_tags) {
            if (active_folder) {
                current_tags = renamed_tags;
                filter.set_tag_section(current_section, current_tags);
                emit navigation_changed();
            } else {
                navigate_tags(current_section, renamed_tags);
            }
        }
    });
    connect(&filter, &LibraryFilter::query_changed, this, [this](const QString &text) {
        if (active_folder && active_folder->query != text)
            leave_collection();
    });
    connect(worker, &Manager::loaded, this, [this](const catalog_snapshot &value) {
        if (value.workspaces.size() < snapshot.workspaces.size() && !restart_pending &&
            profile_status != operation_state::loading) {
            QSet<qint64> retained;
            for (const auto &workspace : value.workspaces)
                retained.insert(workspace.id);
            for (const auto &workspace : snapshot.workspaces)
                if (!retained.contains(workspace.id))
                    settings.remove("appearance/workspaces/" + QString::number(workspace.id));
        }
        snapshot = value;
        if (active_folder) {
            const auto item = std::ranges::find(value.filters, active_collection(), &saved_filter::id);
            if (item == value.filters.cend() || !item->collection || item->collection->paused ||
                !item->collection->accepts_query(item->query)) {
                // Removing or pausing a live rule must not run its old query over every connected folder.
                active_folder.reset();
                navigate("organizer");
                filter.set_query({});
                emit collection_changed();
            } else if (item->query != active_folder->query || item->tag != active_folder->tag ||
                       item->section != active_folder->section || item->collection->target != search_target) {
                apply_filter(*item);
            } else if (!same_filter(*item, *active_folder)) {
                active_folder = *item;
                emit collection_changed();
            }
        }
        clear_stale_scenario_run();
        refresh_tag_filter();
        model.replace(value.applications);
        invalidate_scenario_checks();
        if (!model.find(selected_id))
            selected_id = 0;
        selected_ids.removeIf([this](const qint64 id) { return !model.find(id); });
        emit catalog_changed();
        emit selection_changed();
        emit selections_changed();
    });
    connect(worker, &Manager::processes_sampled, this, &DesktopService::processes_sampled);
    connect(worker, &Manager::state_changed, this, [this](const QVector<app_record> &applications) {
        const bool availability_changed =
            std::any_of(applications.cbegin(), applications.cend(), [this](const auto &app) {
                const auto *previous = model.find(app.id);
                return !previous || previous->available != app.available;
            });
        snapshot.applications = applications;
        model.update_state(applications);
        if (availability_changed)
            invalidate_scenario_checks();
        emit selection_changed();
    });
    connect(
        worker, &Manager::launched, this,
        [this](const qint64 id, const operation_result &result, const launch_context context, const qint64 process_id) {
            if (context.origin == launch_origin::workspace) {
                launching.remove(id);
                workspace_launches.remove(result.id);
                workspaces->launch_finished(result, process_id);
                return;
            }
            const auto from_scenario = context.origin == launch_origin::scenario ? context.generation : 0;
            launching.remove(id);
            if (result.state == operation_state::completed)
                launch_failures.remove(id);
            else if (result.state == operation_state::error)
                launch_failures.insert(id, result.error.user_message);
            if (!from_scenario)
                emit application_launch_finished(id, result);
            if (result.state == operation_state::completed && !from_scenario)
                emit launch_succeeded();
            if (from_scenario && from_scenario == scenario_run_generation && step_index < step_states.size()) {
                step_states[step_index] = result.state == operation_state::completed   ? "success"
                                          : result.state == operation_state::cancelled ? "skipped"
                                                                                       : "error";
                step_errors[step_index] = result.error.user_message;
                clear_stale_scenario_run();
                emit scenario_steps_changed();
            }
            if (!from_scenario || !is_scenario_active() || from_scenario != scenario_generation->load())
                return;
            if (result.state != operation_state::completed) {
                finish_scenario(result.state, result.error);
                emit scenario_changed(QCoreApplication::translate(
                    "Fora.Deck", "The scenario stopped because an application could not be launched."));
                return;
            }
            ++step_index;
            next_scenario_step();
        });
    scenario_timer.setSingleShot(true);
    connect(&updates, &UpdateChecker::operation_changed, this, [this](const operation_result &result) {
        if (result.state == operation_state::loading) {
            update_source_request_id = result.id;
            update_request_id = begin_operation(result.operation);
        } else if (result.id == update_source_request_id) {
            auto mapped = result;
            mapped.id = update_request_id;
            publish_result(mapped);
        }
    });
    connect(&scenario_timer, &QTimer::timeout, this, [this] {
        if (scenario_status == operation_state::loading && step_index < pending_steps.size()) {
            if (!files->is_saving()) {
                step_states[step_index] = "launching";
                emit scenario_steps_changed();
                if (scenario_status != operation_state::loading)
                    return;
            }
            // A write may also start in a direct slot above. Resume this step without repeating its delay.
            if (files->is_saving()) {
                step_states[step_index] = "waiting_files";
                emit scenario_steps_changed();
                return;
            }
            const auto &step = pending_steps[step_index];
            quint64 request = 0;
            if (step.launch_profile.isEmpty())
                request = request_launch(step.application_id, false, true);
            else
                request = request_launch_mode(step.application_id, Application::launch_mode::launch, true,
                                              step.launch_profile);
            if (!request && is_scenario_active()) {
                step_states[step_index] = "error";
                finish_scenario(operation_state::error);
                emit scenario_changed(QCoreApplication::translate(
                    "Fora.Deck", "The scenario stopped because an application could not be launched."));
            }
        }
    });
    worker_thread.setObjectName("catalog_worker");
    worker_thread.start();
}

DesktopService::~DesktopService() {
    watch_stop->store(true);
    discovery_thread.quit();
    discovery_thread.wait();
    worker_thread.requestInterruption();
    ++*catalog_profile_revision;
    // Drain committed saves via saved_paths_changed. A failed initialization may leave the old index on disk.
    files->shutdown();
    workspaces.reset();
    ++*scenario_generation;
    auto expected = discovery_phase::running;
    discovery_cancelled->phase.compare_exchange_strong(expected, discovery_phase::cancelling);
    discovery_cancelled->requested.store(true);
    scenario_timer.stop();
    discovery_pool.clear();
    discovery_pool.waitForDone();
    launch_profile_queue.clear();
    launch_profile_pool.waitForDone();
    // The event loop may already have stopped. Drain queued edits before stopping the catalog thread.
    if (saving_catalog())
        QMetaObject::invokeMethod(worker, [] { QThread::currentThread()->quit(); }, Qt::QueuedConnection);
    else
        worker_thread.quit();
    worker_thread.wait();
}

void DesktopService::complete_onboarding() {
    if (profile_busy() || restart_required() || settings.value("onboarding/completed", false).toBool())
        return;
    settings.setValue("onboarding/completed", true);
    settings.sync();
    refresh_discovery_watch();
}

void DesktopService::complete_first_run() {
    if (!is_first_run())
        return;
    enqueue("complete_first_run", [](Manager &manager) { manager.store->complete_first_run(); });
}

void DesktopService::refresh_availability() {
    if (!is_ready() || profile_busy() || restart_required())
        return;
    enqueue("availability_refresh", [](Manager &manager) { manager.refresh(true); }, operation_error_source::platform);
}

void DesktopService::retry_library() {
    if (is_ready() || is_opening())
        return;
    const auto id = begin_operation("library");
    emit library_open_requested(id);
}

void DesktopService::open_profile_folder() {
    enqueue(
        "folder", [path = settings.fileName()](Manager &) { desktop_platform::open_folder(path); },
        operation_error_source::platform);
}

void DesktopService::restore_library(const QString &path) {
    if (is_ready() || is_opening() || path.isEmpty())
        return;
    const auto id = begin_operation("library");
    emit library_restore_requested(id, path);
}

quint64 DesktopService::begin_operation(const QString &operation) {
    if (operation == "library")
        ++*catalog_profile_revision;
    const auto id = ++*request_sequence;
    publish_result({id, operation, operation_state::loading, {}});
    return id;
}

void DesktopService::publish_result(const operation_result &result) {
    if (result.operation == "complete_first_run") {
        first_run_save_pending = result.state == operation_state::loading;
        if (result.state == operation_state::completed)
            first_run = false;
    }
    if (result.operation == "undo_removal" && result.state == operation_state::completed &&
        !last_removal_exclusions.isEmpty()) {
        auto targets = settings.value("sources/dismissed_targets").toStringList();
        for (const auto &target : std::as_const(last_removal_exclusions))
            targets.removeAll(target);
        last_removal_exclusions.clear();
        settings.setValue("sources/dismissed_targets", targets);
        if (!profile_settings::sync(settings))
            notify(QCoreApplication::translate("Fora.Deck", "Could not save discovery exclusions."));
    }
    if (pending_exclusions_request_id != 0 && result.id == pending_exclusions_request_id &&
        (result.state == operation_state::completed || result.state == operation_state::cancelled ||
         result.state == operation_state::error)) {
        auto exclusions = std::move(pending_exclusions);
        pending_exclusions.clear();
        pending_exclusions_request_id = 0;
        if (result.state == operation_state::completed) {
            const auto previous = settings.value("sources/excluded_configurations").toStringList();
            exclusions.append(previous);
            exclusions.removeDuplicates();
            settings.setValue("sources/excluded_configurations", exclusions);
            if (!profile_settings::sync(settings)) {
                settings.setValue("sources/excluded_configurations", previous);
                resolved_invitations.clear();
                last_failure = {QCoreApplication::translate(
                                    "Fora.Deck", "Import completed, but discovery exclusions could not be saved."),
                                "QSettings sync failed for discovery exclusions", operation_error_source::filesystem};
                emit message(last_failure.user_message);
            } else if (is_invitation_review()) {
                notify(QCoreApplication::translate("Fora.Deck", "Selected items hidden from future scans."));
            }
        }
    }
    if (result.state == operation_state::error && result.operation != "plugin_catalog")
        last_failure = result.error;
    if (result.operation.startsWith("profile_")) {
        if (result.state == operation_state::loading)
            profile_request_id = result.id;
        if (result.id == profile_request_id) {
            profile_status = result.state;
            if (result.operation == "profile_restore" && !restart_pending && result.state != operation_state::loading)
                apply_file_settings();
            GithubTokenStore::lock_profile(settings, profile_busy() || restart_pending);
            emit profile_state_changed();
        }
    }
    if (result.operation == "library") {
        if (result.state == operation_state::loading)
            library_request_id = result.id;
        if (result.id != library_request_id)
            return;
        library_status = result.state;
        opening_error = result.error;
        emit catalog_changed();
        if (is_ready() && startup_inventory_pending && !application_paths::startup_check()) {
            QTimer::singleShot(0, this, [this] {
                if (!startup_inventory_pending)
                    return;
                startup_inventory_pending = false;
                if (!is_discovering())
                    discover(true);
            });
        }
    }
    if (result.id == discovery_request_id) {
        discovery_state = result.state;
        if (result.state != operation_state::loading) {
            if (result.state == operation_state::completed && !resolved_invitations.isEmpty()) {
                discovery_inbox.resolved(resolved_invitations);
                save_discovery_inbox();
            }
            resolved_invitations.clear();
            reviewing = false;
            reviewing_missing = false;
            missing_records.clear();
            pending_inventory.reset();
        }
        if (result.state == operation_state::completed) {
            scan_progress.percent = 100;
            scan_progress.stage = QCoreApplication::translate("Fora.Deck", "Scan complete");
            emit discovery_progress_changed();
        }
        emit discovery_changed();
    }
    if (result.operation == "workspace_launch" && result.state != operation_state::loading) {
        if (const auto id = workspace_launches.take(result.id))
            launching.remove(id);
        workspaces->launch_finished(result);
    }
    if (result.state != operation_state::loading && catalog_writes.remove(result.id))
        emit catalog_write_finished(result.state != operation_state::error);
    emit operation_changed(result);
    // Ошибку запуска уже показывает отдельный результат launch; сценарий сохраняет её для своих подписчиков.
    if (result.state == operation_state::error && result.operation != "run_scenario" &&
        result.operation != "plugin_catalog" && result.operation != "workspace_launch" &&
        !(startup_scan && result.id == discovery_request_id) && !result.error.user_message.isEmpty())
        emit message(result.error.user_message);
}

quint64 DesktopService::enqueue(const QString &operation, std::function<void(Manager &)> task,
                                const operation_error_source source, const quint64 request_id) {
    const auto id = request_id ? request_id : begin_operation(operation);
    if (source == operation_error_source::sqlite || operation == "profile_restore" || operation == "profile_backup" ||
        operation == "export" || operation == "diagnostics")
        catalog_writes.insert(id);
    // A prepared workspace launches catalog entries, independent of writes to the separate My files index.
    const bool busy = operation == "workspace_launch" ? profile_status == operation_state::loading : profile_busy();
    if ((busy || restart_pending) && !operation.startsWith("profile_") && operation != "folder" &&
        operation != "diagnostics") {
        QTimer::singleShot(0, this, [this, id, operation] {
            publish_result(
                {id,
                 operation,
                 operation_state::error,
                 {QCoreApplication::translate("Fora.Deck", "The profile is being restored or requires a restart."),
                  "Profile changes are paused", operation_error_source::library}});
        });
        return id;
    }
    const auto queued = QMetaObject::invokeMethod(
        worker,
        [worker = worker, id, operation, source, task = std::move(task)] {
            // Draining database edits must not start a queued launch or other platform action on exit.
            if (source == operation_error_source::platform && QThread::currentThread()->isInterruptionRequested())
                return;
            worker->execute(id, operation, task, source);
        },
        Qt::QueuedConnection);
    if (!queued) {
        QTimer::singleShot(0, this, [this, id, operation] {
            publish_result({id,
                            operation,
                            operation_state::error,
                            {QCoreApplication::translate("Fora.Deck", "The operation could not be queued."),
                             "Catalog worker invocation failed", operation_error_source::internal}});
        });
    }
    return id;
}

void DesktopService::select(const qint64 id) {
    if (selected_id != id) {
        selected_id = id;
        if (const auto *record = model.find(id))
            launch_profiles(*record);
        emit selection_changed();
    }
}

QStringList DesktopService::approved_content_folders() const {
    auto roots = settings.value("content/roots").toStringList();
    if (roots.isEmpty() || settings.value("content/binding").toString() != profile_settings::profile_identity(settings))
        return {};
    const auto volumes = settings.value("content/volumes").toMap();
    roots.removeIf([&](const auto &root) {
        const auto approved = volumes.value(FileManager::saved_path_identity(root)).toString();
        return approved.isEmpty() || approved != FileManager::content_volume(root);
    });
    return roots;
}

bool DesktopService::limit_content_folders() const {
    const auto binding = settings.value("content/binding").toString();
    return (!binding.isEmpty() && binding != profile_settings::profile_identity(settings)) ||
           settings.value("content/limited", !settings.value("content/roots").toStringList().isEmpty()).toBool();
}

void DesktopService::apply_file_settings() {
    files->set_processing_limits(processing_budget::read_preferences(settings));
    const bool limited = limit_content_folders();
    content_features features;
    features.photos = settings.value("content/photos", true).toBool();
    features.video = settings.value("content/video", true).toBool();
    features.documents = settings.value("content/documents", true).toBool();
    features.ocr = settings.value("content/ocr", false).toBool();
    features.managed_speech = settings.value("content/speech", false).toBool();
    if (features.managed_speech)
        features.speech_model = files->models()->speech_model();
    features.quota_bytes = qBound(1, settings.value("content/quota", 4).toInt(), 256) * 1024LL * 1024 * 1024;
    const auto mode = FileManager::mode_from_setting(settings.value("files/mode", "off").toString());
    files->set_recent_filter(settings.value("files/hidden_recent").toStringList(), recent_cutoff());
    files->configure(mode, settings.value("files/roots").toStringList(),
                     settings.value("files/exclusions").toStringList(),
                     {settings.value("content/enabled", mode != file_search_mode::selected).toBool() &&
                          !application_paths::startup_check(),
                      limited ? approved_content_folders() : QStringList{},
                      settings.value("content/paused", false).toBool(), settings.value("content/volumes").toMap(),
                      !limited, features, settings.value("content/policy").toString() == "manual"});
}

qint64 DesktopService::recent_cutoff() const {
    return qMax<qint64>(0, settings.value("files/recent_since").toLongLong());
}

void DesktopService::clear_recent() {
    if (profile_busy() || restart_required())
        return;
    settings.setValue("files/recent_since", QDateTime::currentMSecsSinceEpoch());
    const auto saved = profile_settings::sync(settings);
    files->set_recent_filter(settings.value("files/hidden_recent").toStringList(), recent_cutoff());
    notify(saved ? QCoreApplication::translate("Fora.Deck", "Recent items cleared.")
                 : QCoreApplication::translate("Fora.Deck", "Could not save the settings file."));
}

void DesktopService::set_file_target(file_search_target target) {
    if (search_target == target)
        return;
    leave_collection();
    search_target = target;
    emit file_target_changed();
}

void DesktopService::select_file(const QString &path, const QString &volume_root, const QString &volume_device,
                                 const QString &match_detail, qint64 size, qint64 modified, qint64 revision) {
    if (selected_file_path == path && selected_file_volume_root == volume_root &&
        selected_file_volume_device == volume_device && selected_match_detail == match_detail &&
        selected_match_revision == revision && selected_match_size == size && selected_match_modified == modified)
        return;
    selected_file_path = path;
    selected_file_volume_root = volume_root;
    selected_file_volume_device = volume_device;
    selected_match_detail = match_detail;
    selected_match_size = size;
    selected_match_modified = modified;
    selected_match_revision = revision;
    emit file_selection_changed();
}

QFuture<DesktopService::file_details> DesktopService::inspect_selected_file() const {
    // Capture only the selection. Disk access and MIME detection must not delay the first paint.
    return QtConcurrent::run(
        [path = selected_file_path, root = selected_file_volume_root, device = selected_file_volume_device] {
            const QFileInfo info(path);
            const auto mime = QMimeDatabase{}.mimeTypeForFile(info, QMimeDatabase::MatchExtension);
            const auto type = mime.comment();
            const bool available = FileManager::can_open(path, root, device);
            return file_details{type.isEmpty() ? mime.name() : type, available ? info.lastModified() : QDateTime{},
                                available ? info.size() : -1, available};
        });
}

void DesktopService::navigate_from_ui(const QString &section, QWidget *initiator) {
    navigate(section);
    if (section == "storage")
        service_settings::offer(*this, metadata_service::entry::drives, initiator);
}

void DesktopService::navigate(const QString &section, const QString &tag) {
    // Keep earlier external navigation commands pointing to the merged pages.
    navigate_tags(section == "running"     ? QStringLiteral("system_monitor")
                  : section == "scenarios" ? QStringLiteral("workspaces")
                                           : section,
                  tag.isEmpty() ? QStringList{} : QStringList{tag});
}

void DesktopService::navigate_tags(const QString &section, const QStringList &tags) {
    leave_collection();
    selected_file_path.clear();
    selected_match_detail.clear();
    current_section = section;
    current_tags = tags;
    current_tags.removeDuplicates();
    if (section != "library" && section != "favorites")
        files_selected = false;
    filter.set_tag_section(section, current_tags);
    emit navigation_changed();
}

QString DesktopService::saved_filter_query() const {
    auto query = filter.text();
    // Saved filters store one sidebar tag; preserve the others as exact query conditions.
    for (qsizetype index = 1; index < current_tags.size(); ++index) {
        const auto token = '#' + current_tags[index];
        if (searching_files() && collection_options().expressions) {
            const auto expression = search_query::parse_file_expression(query);
            if (expression.valid() && expression.tree) {
                query = expression.with_filter(token);
                continue;
            }
        }
        query += (query.isEmpty() || query.back().isSpace() ? QString{} : QStringLiteral(" ")) + token;
    }
    return query;
}

void DesktopService::set_searching_files(const bool selected) {
    if (files->moving_indexes())
        return;
    const bool enabled = selected && files->is_enabled();
    if (files_selected == enabled)
        return;
    files_selected = enabled;
    selected_file_path.clear();
    selected_match_detail.clear();
    if (enabled)
        navigate("library");
    else
        refresh_tag_filter(true);
}

void DesktopService::refresh_tag_filter(const bool mode_changed) {
    // A saved tag remains a criterion even if the last matching file is temporarily missing.
    if (!mode_changed && active_folder)
        return;
    auto remaining = current_tags;
    const auto file_tags = !remaining.isEmpty() && searching_files() ? files->tag_names() : QStringList{};
    remaining.removeIf([&](const QString &tag) { return !has_tag(snapshot.tags, tag) && !has_tag(file_tags, tag); });
    if (mode_changed || remaining != current_tags)
        navigate_tags(current_section, remaining);
}

quint64 DesktopService::save_application(app_record record) {
    return enqueue("application", [record = std::move(record)](Manager &worker) { worker.save_application(record); });
}

quint64 DesktopService::change_application(const qint64 id, std::function<void(app_record &)> change) {
    return enqueue("application", [id, change = std::move(change)](Manager &manager) {
        const auto current = std::ranges::find(std::as_const(manager.catalog.applications), id, &app_record::id);
        if (current == manager.catalog.applications.cend())
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck", "The application was not found in the library.")
                    .toStdString());
        // Apply only the requested field to the worker's latest record.
        auto updated = *current;
        change(updated);
        manager.save_application(updated);
    });
}

quint64 DesktopService::set_application_favorite(const qint64 id, const bool favorite) {
    return change_application(id, [favorite](app_record &record) { record.favorite = favorite; });
}

quint64 DesktopService::set_application_default_profile(const qint64 id, const QString &profile) {
    return change_application(id, [profile](app_record &record) { record.default_launch_profile = profile; });
}

quint64 DesktopService::resolve_application(const QString &path) {
    return enqueue(
        "resolve", [path](Manager &worker) { worker.resolve_application(path); }, operation_error_source::platform);
}

void DesktopService::select_applications(const QVector<qint64> &ids) {
    if (selected_ids == ids)
        return;
    selected_ids = ids;
    emit selections_changed();
}

void DesktopService::remove_application(const qint64 id) {
    remove_applications({id});
}

void DesktopService::remove_applications(const QVector<qint64> &ids) {
    if (workspaces->active() || workspaces->capturing()) {
        notify(QCoreApplication::translate("Workspaces", "Finish the workspace operation first."));
        return;
    }
    if (ids.isEmpty())
        return;
    if (is_scenario_active()) {
        notify(QCoreApplication::translate("Fora.Deck", "Stop the scenario before removing applications."));
        return;
    }
    enqueue("remove_application", [ids](Manager &worker) { worker.remove_applications(ids); });
}

void DesktopService::undo_removal() {
    if (!undo_available || !is_ready())
        return;
    if (workspaces->active() || workspaces->capturing()) {
        notify(QCoreApplication::translate("Workspaces", "Finish the workspace operation first."));
        return;
    }
    if (is_scenario_active()) {
        notify(QCoreApplication::translate("Fora.Deck", "Stop the scenario before restoring applications."));
        return;
    }
    enqueue("undo_removal", [](Manager &worker) { worker.undo_removal(); });
}

quint64 DesktopService::update_metadata(const QVector<qint64> &ids, const QStringList &add_tags,
                                        const QStringList &remove_tags, const int favorite) {
    return enqueue("metadata", [ids, add_tags, remove_tags, favorite](Manager &worker) {
        worker.update_metadata(ids, add_tags, remove_tags, favorite);
    });
}

quint64 DesktopService::save_filter(saved_filter record) {
    if (record.id) {
        const auto found = std::ranges::find(snapshot.filters, record.id, &saved_filter::id);
        if (found != snapshot.filters.cend() && found->collection)
            return update_collection(*found, std::move(record));
    }
    return enqueue("filter", [record = std::move(record)](Manager &worker) { worker.save_filter(record); });
}

quint64 DesktopService::update_collection(const saved_filter &original, saved_filter edited) {
    return enqueue("filter", [original, edited = std::move(edited)](Manager &manager) {
        if (edited.id != original.id || !edited.collection)
            throw std::invalid_argument(stale_collection().toStdString());
        manager.save_filter(edited, check_collection(original));
    });
}

void DesktopService::remove_collection(const saved_filter &original) {
    enqueue("remove_filter",
            [original](Manager &manager) { manager.remove_filter(original.id, check_collection(original)); });
}

void DesktopService::remove_filter(const qint64 id) {
    enqueue("remove_filter", [id](Manager &worker) { worker.remove_filter(id); });
}

void DesktopService::leave_collection() {
    if (!active_folder)
        return;
    active_folder.reset();
    emit collection_changed();
}

void DesktopService::exclude_collection_file(const QString &path) {
    if (!active_folder || !active_folder->collection->accepts(path) || !QFileInfo(path).isAbsolute())
        return;
    enqueue("filter", [id = active_collection(), key = normalized_path(path)](Manager &manager) {
        change_collection(manager, id, [&](file_collection &rule) {
            if (rule.accepts(key))
                rule.excluded.insert(key);
        });
    });
}

void DesktopService::set_collection_paused(qint64 id, bool paused) {
    // Pause only the latest rule. A preceding exclusion may still be queued on the catalog worker.
    enqueue("filter", [id, paused](Manager &manager) {
        change_collection(manager, id, [paused](file_collection &rule) { rule.paused = paused; });
    });
}

void DesktopService::apply_filter(const saved_filter &record) {
    if (record.collection) {
        if (!record.collection->accepts_query(record.query)) {
            notify(QCoreApplication::translate("Fora.Deck", "Invalid saved filter."));
            return;
        }
        if (!files->is_enabled() || record.collection->paused) {
            notify(record.collection->paused ? QCoreApplication::translate("Fora.Deck", "This smart folder is paused.")
                                             : QCoreApplication::translate("Fora.Deck", "Connect a folder first."));
            return;
        }
        if (!current_collection(snapshot, record)) {
            notify(stale_collection());
            return;
        }
        // Navigation, source and query each start searches. Publish all restrictions before the first signal.
        const bool changed_target = search_target != record.collection->target;
        files_selected = true;
        search_target = record.collection->target;
        current_section = record.section;
        current_tags = record.tag.isEmpty() ? QStringList{} : QStringList{record.tag};
        selected_file_path.clear();
        selected_match_detail.clear();
        active_folder = record;
        filter.set_tag_section(current_section, current_tags);
        filter.set_query(record.query);
        if (changed_target)
            emit file_target_changed();
        emit navigation_changed();
        emit collection_changed();
        return;
    }
    set_searching_files(false);
    // A saved running filter still needs the library query, tag and sort order.
    navigate_tags(record.section, record.tag.isEmpty() ? QStringList{} : QStringList{record.tag});
    filter.set_query(record.query);
    filter.set_sort_mode(record.sort_mode, record.sort_order);
}

void DesktopService::clear_filters() {
    navigate("library");
    filter.set_query({});
    filter.set_sort_mode(0);
}

quint64 DesktopService::save_tag(const QString &old_name, const QString &new_name) {
    return enqueue("tag", [old_name, new_name](Manager &worker) { worker.save_tag(old_name, new_name); });
}

void DesktopService::remove_tag(const QString &name) {
    enqueue("remove_tag", [name](Manager &worker) { worker.remove_tag(name); });
}

quint64 DesktopService::capture_workspace() {
    if (!is_ready() || profile_busy() || restart_pending || is_scenario_active())
        return 0;
    return workspaces->capture(snapshot.applications);
}

quint64 DesktopService::prepare_workspace(const qint64 id, const qint64 retry_item_id) {
    if (!is_ready() || profile_busy() || restart_pending || is_scenario_active() || workspaces->active() ||
        is_discovering()) {
        notify(QCoreApplication::translate("Workspaces", "Finish the current operation before running a workspace."));
        return 0;
    }
    const auto found = std::ranges::find(snapshot.workspaces, id, &workspace_record::id);
    if (found == snapshot.workspaces.cend()) {
        notify(QCoreApplication::translate("Workspaces", "The workspace was removed."));
        return 0;
    }
    if (retry_item_id && !workspaces->matches_catalog(snapshot))
        return 0;
    const auto run_id = workspaces->prepare(*found, snapshot.applications, retry_item_id);
    if (run_id)
        emit workspace_prepared(id);
    return run_id;
}

quint64 DesktopService::export_workspace_diagnostics(const QString &path) {
    if (path.isEmpty() || workspaces->outcome() == workspace_outcome::none)
        return 0;
    auto diagnostics = workspaces->diagnostics();
    diagnostics.insert("application_version", QCoreApplication::applicationVersion());
    diagnostics.insert("session", QGuiApplication::platformName());
    const auto report = QJsonDocument(diagnostics).toJson();
    return enqueue(
        "diagnostics",
        [path, report, settings_path = settings.fileName()](Manager &manager) {
            manager.export_diagnostics(path, report, settings_path);
        },
        operation_error_source::filesystem);
}

quint64 DesktopService::save_workspace(workspace_record record, std::optional<workspace_record> expected) {
    return enqueue("save_workspace", [record = std::move(record), expected = std::move(expected)](Manager &manager) {
        catalog_write_check check;
        if (expected) {
            check.validate = [id = record.id, &expected](const catalog_snapshot &current) {
                const auto found = std::ranges::find(current.workspaces, id, &workspace_record::id);
                if (found == current.workspaces.cend() || *found != *expected)
                    throw std::invalid_argument(
                        QCoreApplication::translate("Workspaces", "The resource list has changed.").toStdString());
            };
        }
        manager.save_workspace(record, check);
    });
}

quint64 DesktopService::remove_workspace(const qint64 id) {
    return enqueue("remove_workspace", [id](Manager &manager) { manager.remove_workspace(id); });
}

quint64 DesktopService::save_scenario(scenario_record record) {
    return enqueue("scenario", [record = std::move(record)](Manager &worker) { worker.save_scenario(record); });
}

void DesktopService::remove_scenario(const qint64 id) {
    enqueue("remove_scenario", [id](Manager &worker) { worker.remove_scenario(id); });
}

void DesktopService::launch(const qint64 id, const bool new_instance, const bool scenario) {
    request_launch(id, new_instance, scenario);
}

quint64 DesktopService::request_launch(const qint64 id, const bool new_instance, const bool scenario) {
    const auto mode = new_instance ? desktop_platform::launch_mode::new_instance
                      : settings.value("behavior/relaunch", "activate").toString() == "activate"
                          ? desktop_platform::launch_mode::activate
                          : desktop_platform::launch_mode::launch;
    return request_launch_mode(id, mode, scenario);
}

quint64 DesktopService::request_launch_profile(const qint64 id, const QString &profile) {
    return request_launch_mode(id, Application::launch_mode::launch, false, profile);
}

quint64 DesktopService::request_launch_mode(const qint64 id, const Application::launch_mode mode, const bool scenario,
                                            const QString &profile, const std::optional<one_shot_launch> &once) {
    if (!is_ready() || !id || profile_busy() || restart_pending)
        return 0;
    if (launching.contains(id)) {
        if (scenario) {
            cancel_scenario();
            notify(QCoreApplication::translate(
                "Fora.Deck", "The application is still starting. Try the scenario again after it has started."));
        }
        return 0;
    }
    auto checked = once;
    if (scenario) {
        const auto selected = scenario_targets.constFind(id);
        if (selected == scenario_targets.cend() || (scenario_authority && !scenario_authority->load()))
            return 0;
        checked = one_shot_launch{
            *selected, {}, scenario_authority ? scenario_authority : std::make_shared<std::atomic_bool>(true)};
    }
    launching.insert(id);
    const auto generation = scenario ? scenario_generation->load() : 0;
    return enqueue(
        "launch",
        [id, mode, generation, token = scenario_generation, profile, once = std::move(checked),
         launcher = launch_application](Manager &worker) {
            const launch_context context{generation ? launch_origin::scenario : launch_origin::manual, generation};
            worker.launch_record(id, mode, context, token, launcher, profile, {}, once);
        },
        operation_error_source::platform);
}

void DesktopService::sync_process_monitoring() {
    const bool memory = settings.value("monitoring/memory", true).toBool();
    const bool cpu = settings.value("monitoring/cpu", true).toBool();
    model.set_process_display(memory, cpu);
    QMetaObject::invokeMethod(
        worker, [worker = worker, memory, cpu] { worker->set_process_monitoring(memory, cpu); }, Qt::AutoConnection);
}

void DesktopService::terminate_application(const qint64 id) {
    const auto *record = model.find(id);
    if (!is_ready() || profile_busy() || restart_pending || !record || !record->running)
        return;
    enqueue("terminate", [id](Manager &worker) { worker.terminate_application(id); }, operation_error_source::platform);
}

void DesktopService::open_folder(const qint64 id) {
    request_application_folder(id, {});
}

quint64 DesktopService::request_application_folder(const qint64 id, const std::shared_ptr<std::atomic_bool> &active) {
    if (const auto *record = model.find(id);
        record && (Application::file_target(*record) || !record->installation_directory.isEmpty()))
        return enqueue(
            "folder",
            [path = record->installation_directory.isEmpty() ? record->path : record->installation_directory + "/.",
             active](Manager &) {
                if (active && !active->load())
                    throw DiscoveryCancelled();
                desktop_platform::open_folder(path);
            },
            operation_error_source::platform);
    return 0;
}

void DesktopService::run_scenario(const qint64 id) {
    if (!is_ready() || !id || profile_busy() || restart_pending)
        return;
    if (workspaces->active()) {
        notify(QCoreApplication::translate("Workspaces", "Stop the workspace before running a scenario."));
        return;
    }
    if (is_scenario_active()) {
        notify(QCoreApplication::translate("Fora.Deck", "A scenario is already running. Stop it first."));
        return;
    }
    pending_scenario_id = id;
    scenario_status = operation_state::ready;
    running_scenario_id = 0;
    scenario_run_generation = 0;
    pending_steps.clear();
    step_states.clear();
    step_errors.clear();
    emit scenario_steps_changed();
    emit scenario_changed(QCoreApplication::translate("Fora.Deck", "Checking scenario…"));
    check_scenario(id, true);
}

void DesktopService::start_scenario(const qint64 id, const QVector<app_record> &checked) {
    if (!is_ready() || profile_busy() || restart_pending)
        return;
    for (const auto &record : snapshot.scenarios) {
        if (record.id == id) {
            if (std::none_of(record.steps.cbegin(), record.steps.cend(),
                             [](const auto &step) { return step.enabled; })) {
                notify(QCoreApplication::translate("Fora.Deck", "The scenario has no enabled applications."));
                return;
            }
            pending_steps = record.steps;
            // The UI can receive a different catalog while a step waits. Keep only the preflight targets.
            QSet<qint64> targets;
            for (const auto &step : std::as_const(pending_steps))
                if (step.enabled)
                    targets.insert(step.application_id);
            scenario_targets.clear();
            for (const auto &app : checked)
                if (targets.contains(app.id))
                    scenario_targets.insert(app.id, app);
            step_states.clear();
            step_errors.clear();
            for (const auto &step : pending_steps) {
                step_states.append(step.enabled ? "waiting" : "skipped");
                step_errors.append(QString{});
            }
            running_scenario_id = id;
            scenario_name = record.name;
            scenario_run_generation = ++*scenario_generation;
            step_index = 0;
            scenario_status = operation_state::loading;
            scenario_request_id = begin_operation("run_scenario");
            next_scenario_step();
            return;
        }
    }
}

QStringList DesktopService::scenario_issues(const qint64 id) const {
    return scenario_check_results.value(id);
}

void DesktopService::invalidate_scenario_checks() {
    scenario_check_results.clear();
    scenario_check_requests.clear();
    if (pending_scenario_id)
        check_scenario(pending_scenario_id, true);
    emit scenario_check_changed(0);
}

void DesktopService::check_scenario(const qint64 id, const bool force) {
    if (!id || !is_ready() || profile_busy() || restart_pending ||
        (!force && (scenario_check_results.contains(id) || scenario_check_requests.contains(id))))
        return;
    const auto found = std::find_if(snapshot.scenarios.cbegin(), snapshot.scenarios.cend(),
                                    [id](const auto &record) { return record.id == id; });
    const auto record = found == snapshot.scenarios.cend() ? scenario_record{} : *found;
    const auto request = ++scenario_check_sequence;
    scenario_check_results.remove(id);
    scenario_check_requests.insert(id, request);
    auto *watcher = new QFutureWatcher<QStringList>(this);
    const auto applications = snapshot.applications;
    connect(watcher, &QFutureWatcher<QStringList>::finished, this, [this, watcher, id, request, applications] {
        watcher->deleteLater();
        if (scenario_check_requests.value(id) != request)
            return;
        scenario_check_requests.remove(id);
        QStringList issues;
        try {
            issues = watcher->result();
        } catch (const std::exception &) {
            issues = {QCoreApplication::translate("Fora.Deck", "Could not check the scenario.")};
        }
        scenario_check_results.insert(id, issues);
        emit scenario_check_changed(id);
        // Keep an accepted run pending until the profile write finishes and the current catalog is checked again.
        if (pending_scenario_id != id || profile_busy() || scenario_check_requests.contains(id) ||
            !scenario_check_results.contains(id))
            return;
        pending_scenario_id = 0;
        if (!issues.isEmpty()) {
            scenario_status = operation_state::error;
            emit scenario_changed(QCoreApplication::translate("Fora.Deck", "Fix the scenario before running it:"));
            notify(QCoreApplication::translate("Fora.Deck", "Fix the scenario before running it:") + "\n" +
                   issues.first());
            return;
        }
        start_scenario(id, applications);
    });
    watcher->setFuture(QtConcurrent::run(&launch_profile_pool, [record, applications] {
        if (!record.id)
            return QStringList{QCoreApplication::translate("Fora.Deck", "The scenario was not found.")};
        return Manager::scenario_issues(record, applications);
    }));
}

void DesktopService::next_scenario_step() {
    while (step_index < pending_steps.size() && !pending_steps[step_index].enabled)
        ++step_index;
    if (step_index >= pending_steps.size()) {
        finish_scenario(operation_state::completed);
        emit scenario_changed(QCoreApplication::translate("Fora.Deck", "Scenario “") + scenario_name +
                              QCoreApplication::translate("Fora.Deck", "” completed."));
        return;
    }
    emit scenario_changed(QCoreApplication::translate("Fora.Deck", "%1 · step %2 of %3")
                              .arg(scenario_name)
                              .arg(step_index + 1)
                              .arg(pending_steps.size()));
    step_states[step_index] = pending_steps[step_index].delay_ms > 0 ? "delaying" : "waiting";
    emit scenario_steps_changed();
    scenario_timer.start(qMax(0, pending_steps[step_index].delay_ms));
}

void DesktopService::cancel_scenario() {
    if (!is_scenario_active())
        return;
    if (pending_scenario_id) {
        pending_scenario_id = 0;
        scenario_status = operation_state::cancelled;
    } else
        finish_scenario(operation_state::cancelled);
    emit scenario_changed(QCoreApplication::translate(
        "Fora.Deck", "The scenario stopped. Applications already opened will keep running."));
}

void DesktopService::finish_scenario(const operation_state state, const operation_error &error) {
    ++*scenario_generation;
    scenario_status = state;
    scenario_targets.clear();
    scenario_timer.stop();
    for (auto &step_state : step_states)
        if (step_state == "waiting" || step_state == "waiting_files" || step_state == "delaying")
            step_state = "skipped";
    clear_stale_scenario_run();
    emit scenario_steps_changed();
    publish_result({scenario_request_id, "run_scenario", state, error});
}

void DesktopService::clear_stale_scenario_run() {
    if (is_scenario_active() || !running_scenario_id || step_states.contains("launching"))
        return;
    const auto found = std::find_if(snapshot.scenarios.cbegin(), snapshot.scenarios.cend(),
                                    [this](const auto &record) { return record.id == running_scenario_id; });
    const auto same_step = [](const scenario_step &left, const scenario_step &right) {
        return left.application_id == right.application_id && left.delay_ms == right.delay_ms &&
               left.enabled == right.enabled && left.launch_profile == right.launch_profile;
    };
    if (found == snapshot.scenarios.cend() || !std::equal(pending_steps.cbegin(), pending_steps.cend(),
                                                          found->steps.cbegin(), found->steps.cend(), same_step)) {
        running_scenario_id = 0;
        pending_steps.clear();
        step_states.clear();
        step_errors.clear();
    }
}

QString DesktopService::scenario_step_status(const qsizetype index) const {
    if (index < 0 || index >= step_states.size())
        return {};
    const auto &state = step_states[index];
    QString text;
    if (state == "waiting" || state == "waiting_files")
        text = QCoreApplication::translate("Fora.Deck", "Waiting");
    else if (state == "delaying")
        text = QCoreApplication::translate("Fora.Deck", "Delay");
    else if (state == "launching")
        text = QCoreApplication::translate("Fora.Deck", "Launching");
    else if (state == "success")
        text = QCoreApplication::translate("Fora.Deck", "Success");
    else if (state == "error")
        text = QCoreApplication::translate("Fora.Deck", "Error");
    else
        text = QCoreApplication::translate("Fora.Deck", "Skipped");
    if (!step_errors[index].isEmpty())
        text += ": " + step_errors[index];
    return text;
}

bool DesktopService::begin_catalog_preview(const QString &operation, const bool at_startup) {
    if (is_discovering() || !is_ready() || profile_busy() || restart_pending)
        return false;
    preview_operation = operation;
    current_scan = scan_origin::regular;
    incomplete_sources.clear();
    reviewing = false;
    preview_records.clear();
    preview_issues.clear();
    missing_records.clear();
    pending_inventory.reset();
    reviewing_missing = false;
    startup_scan = at_startup;
    discovery_state = operation_state::loading;
    discovery_request_id = begin_operation(operation);
    discovery_cancelled = std::make_shared<discovery_control>();
    scan_progress = {-1, 0, 0, QCoreApplication::translate("Fora.Deck", "Preparing import preview…")};
    emit discovery_changed();
    emit discovery_progress_changed();
    return true;
}

void DesktopService::present_catalog_preview(QVector<app_record> records, QVector<discovery_issue> issues) {
    if (is_scan_preview()) {
        const auto exclusions = settings.value("sources/excluded_configurations").toStringList();
        const auto dismissed = settings.value("sources/dismissed_targets").toStringList();
        QSet<QString> known;
        for (const auto &record : snapshot.applications)
            known.insert(Application::launch_key(record));
        const auto excluded_by_user = [&](const app_record &record) {
            const auto key = launch_configuration_key(record.path, record.arguments, record.working_directory);
            auto excluded = exclusions.contains(key) || dismissed.contains(Application::target_key(record));
#ifdef Q_OS_WIN
            // Keep exclusions saved before empty and default directories became equivalent.
            if (!excluded && key == launch_configuration_key(record.path, record.arguments, {}))
                excluded = exclusions.contains(launch_configuration_key(record.path, record.arguments, {}, false));
#endif
            if (!excluded)
                return false;
            issues.append({record.discovery_source.isEmpty() ? record.path : record.discovery_source,
                           QCoreApplication::translate("Fora.Deck", "Excluded by the user."),
                           discovery_issue_kind::skipped});
            return true;
        };
        if (pending_inventory) {
            pending_inventory->updates.removeIf([&](const path_relocation &change) {
                const auto *saved = model.find(change.application_id);
                if (!saved || saved->configuration_id != change.expected_configuration_id)
                    return true;
                auto updated = *saved;
                updated.path = change.new_path;
                updated.working_directory = change.new_directory;
                return excluded_by_user(updated);
            });
        }
        records.removeIf([&](const app_record &record) {
            return known.contains(Application::launch_key(record)) || excluded_by_user(record);
        });
    }
    const bool automatic_removal = scan_auto_remove && automatic_removals(settings);
    if (is_scan_preview() && discovery_watch && !discovery_cancelled->additions_only) {
        const bool background = discovery_cancelled->background;
        const auto previous = discovery_inbox.pending();
        const auto previous_reviewable = discovery_inbox.reviewable();
        discovery_inbox.reconcile(scan_sources.groups(), incomplete_sources, records,
                                  automatic_removal ? QVector<app_record>{} : missing_records,
                                  current_scan == scan_origin::background || is_invitation_review());
        if (previous != discovery_inbox.pending())
            save_discovery_inbox();
        else if (previous_reviewable != discovery_inbox.reviewable())
            emit discovery_inbox_changed();
        if (background) {
            // End the scan while the user is deciding. Keep imports, settings and future checks available.
            records.clear();
            if (!automatic_removal)
                missing_records.clear();
            auto &known = pending_inventory->records;
            QHash<QString, const app_record *> installed;
            for (const auto &saved : snapshot.applications)
                installed.insert(Application::launch_key(saved), &saved);
            known.removeIf([&](const app_record &record) {
                const auto *saved = installed.value(Application::launch_key(record));
                if (!saved)
                    return true;
                const auto recorded = [&](const QString &source) {
                    return source.isEmpty() || source == saved->discovery_source ||
                           saved->discovery_sources.contains(source);
                };
                return (record.installation_directory.isEmpty() ||
                        record.installation_directory == saved->installation_directory) &&
                       (record.executable_path.isEmpty() || record.executable_path == saved->executable_path) &&
                       (record.icon_path.isEmpty() || record.icon_path == saved->icon_path) &&
                       recorded(record.discovery_source) && std::ranges::all_of(record.discovery_sources, recorded);
            });
            if (missing_records.isEmpty() && known.isEmpty() && pending_inventory->updates.isEmpty()) {
                publish_result({discovery_request_id, preview_operation, operation_state::completed, {}});
                return;
            }
        } else if (is_invitation_review() || startup_scan) {
            if (is_invitation_review()) {
                // A delayed approval only covers the choices being reviewed now.
                pending_inventory->records.clear();
                pending_inventory->updates.clear();
                pending_inventory->cleanup_candidates.clear();
                if (automatic_removal)
                    missing_records.clear();
            }
            const auto skip = [&](const app_record &record, bool removal) {
                return discovery_inbox.reviewable().contains(DiscoveryInbox::key(record, removal)) !=
                       is_invitation_review();
            };
            records.removeIf([&](const app_record &record) { return skip(record, false); });
            if (!automatic_removal)
                missing_records.removeIf([&](const app_record &record) { return skip(record, true); });
            if (is_invitation_review() && records.isEmpty() && missing_records.isEmpty()) {
                notify(QCoreApplication::translate("Fora.Deck", "No changes are available to review."));
                publish_result({discovery_request_id, preview_operation, operation_state::completed, {}});
                return;
            }
        }
    }
    preview_records = std::move(records);
    preview_issues = std::move(issues);
    reviewing = true;
    if (!missing_records.isEmpty()) {
        reviewing_missing = true;
        // A missing or invalid value from an older failed save must keep confirmation enabled.
        if (automatic_removal) {
            // Let an uninstaller/updater finish before the independent check at commit time.
            QTimer::singleShot(1500, this, [this, cancelled = discovery_cancelled] {
                if (cancelled != discovery_cancelled || cancelled->requested.load() || !reviewing_missing)
                    return;
                if (!automatic_removals(settings)) {
                    cancel_discovery();
                    return;
                }
                QVector<int> rows;
                for (int row = 0; row < missing_records.size(); ++row)
                    rows.append(row);
                apply_catalog_preview(rows, false);
            });
            return;
        }
        emit catalog_preview_ready();
        return;
    }
    continue_inventory_review();
}

void DesktopService::continue_inventory_review() {
    if (is_scan_preview() && preview_records.isEmpty()) {
        apply_catalog_preview({}, false);
        return;
    }
    reviewing = true;
    scan_progress = {90, 0, preview_records.size(),
                     QCoreApplication::translate("Fora.Deck", "Review applications before import")};
    emit discovery_progress_changed();
    emit catalog_preview_ready();
}

void DesktopService::keep_missing_applications() {
    if (!reviewing_missing)
        return;
    reviewing_missing = false;
    for (const auto &record : std::as_const(missing_records)) {
        const auto token = DiscoveryInbox::key(record, true);
        if (discovery_inbox.pending().contains(token))
            resolved_invitations.insert(token);
    }
    missing_records.clear();
    // Open the next dialog after the current dialog has processed rejection.
    QTimer::singleShot(0, this, [this] {
        if (is_discovering() && !discovery_cancelled->requested.load())
            continue_inventory_review();
    });
}

void DesktopService::clear_discovery_exclusions() {
    if (profile_busy() || restart_pending || is_discovering())
        return;
    QVariantMap previous;
    for (const auto *key : {"sources/excluded_configurations", "sources/dismissed_targets"}) {
        if (settings.contains(key))
            previous.insert(key, settings.value(key));
        settings.remove(key);
    }
    if (!profile_settings::sync(settings)) {
        for (auto it = previous.cbegin(); it != previous.cend(); ++it)
            settings.setValue(it.key(), it.value());
        profile_settings::sync(settings);
        notify(QCoreApplication::translate("Fora.Deck", "Could not save discovery exclusions."));
        return;
    }
    last_removal_exclusions.clear();
    notify(QCoreApplication::translate("Fora.Deck", "Discovery exclusions cleared."));
}

void DesktopService::apply_catalog_preview(const QVector<int> &rows, const bool remember_exclusions,
                                           import_conflict_policy policy) {
    if (!reviewing || !is_discovering())
        return;
    if (is_scan_preview() && !reviewing_missing && pending_inventory &&
        (!rows.isEmpty() || !pending_inventory->confirmed_removals.isEmpty() ||
         !pending_inventory->cleanup_candidates.isEmpty())) {
        recheck_discovery(rows, remember_exclusions);
        return;
    }
    commit_catalog_preview(rows, remember_exclusions, policy, false);
}

void DesktopService::ignore_discovery_rows(const QVector<int> &rows) {
    if (is_invitation_review() && !reviewing_missing && reviewing && is_discovering() && !rows.isEmpty())
        commit_catalog_preview(rows, true, import_conflict_policy::skip, true);
}

void DesktopService::commit_catalog_preview(const QVector<int> &rows, const bool remember_exclusions,
                                            import_conflict_policy policy, const bool ignore) {
    const QSet<int> selected_rows(rows.cbegin(), rows.cend());
    if (reviewing_missing) {
        if (is_scenario_active()) {
            notify(QCoreApplication::translate("Fora.Deck", "Stop the scenario before removing applications."));
            keep_missing_applications();
            return;
        }
        auto &removed = pending_inventory->confirmed_removals;
        for (int row = 0; row < missing_records.size(); ++row)
            if (selected_rows.contains(row))
                removed.append(missing_records[row]);
        keep_missing_applications();
        return;
    }
    QVector<app_record> applications;
    auto issues = preview_issues;
    auto exclusions = settings.value("sources/excluded_configurations").toStringList();
    const auto dismissed = settings.value("sources/dismissed_targets").toStringList();
    for (int row = 0; row < preview_records.size(); ++row) {
        const auto &record = preview_records[row];
        if (is_scan_preview() && dismissed.contains(Application::target_key(record)))
            continue;
        const bool selected = selected_rows.contains(row);
        if (is_scan_preview() && (selected || (remember_exclusions && !ignore))) {
            const auto token = DiscoveryInbox::key(record);
            if (discovery_inbox.pending().contains(token))
                resolved_invitations.insert(token);
        }
        if (selected && !ignore) {
            applications.append(record);
        } else {
            issues.append({record.discovery_source.isEmpty() ? record.path : record.discovery_source,
                           QCoreApplication::translate("Fora.Deck", "Not selected for import."),
                           discovery_issue_kind::skipped});
            if (remember_exclusions && is_scan_preview() && (!ignore || selected))
                exclusions.append(launch_configuration_key(record.path, record.arguments, record.working_directory));
        }
    }
    if (remember_exclusions && is_scan_preview()) {
        exclusions.removeDuplicates();
        pending_exclusions = std::move(exclusions);
        pending_exclusions_request_id = discovery_request_id;
    }
    reviewing = false;
    preview_records.clear();
    scan_progress.stage = ignore ? QCoreApplication::translate("Fora.Deck", "Saving discovery exclusions…")
                                 : QCoreApplication::translate("Fora.Deck", "Adding applications to the library");
    emit discovery_progress_changed();
    if (!is_json_preview())
        policy = import_conflict_policy::skip;
    if (pending_inventory && is_scenario_active()) {
        pending_inventory->confirmed_removals.clear();
        pending_inventory->cleanup_candidates.clear();
        pending_inventory->updates.clear();
    }
    const auto report_progress = [this, request_id = discovery_request_id,
                                  last_percent = -1](const qsizetype processed, const qsizetype total) mutable {
        const auto percent = total > 0 ? 90 + static_cast<int>(9.0 * processed / total) : 99;
        if (percent == last_percent)
            return;
        last_percent = percent;
        QMetaObject::invokeMethod(
            this,
            [this, request_id, processed, total, percent] {
                if (request_id != discovery_request_id || !is_discovering() || discovery_cancelled->requested.load())
                    return;
                scan_progress = {percent, processed, total,
                                 QCoreApplication::translate("Fora.Deck", "Adding applications to the library")};
                emit discovery_progress_changed();
            },
            Qt::QueuedConnection);
    };
    enqueue(
        preview_operation,
        [applications = std::move(applications), issues = std::move(issues), cancelled = discovery_cancelled, policy,
         report_progress, quiet = startup_scan || ignore,
         inventory = std::move(pending_inventory)](Manager &worker) mutable {
            worker.apply_catalog_preview(applications, std::move(issues), cancelled, policy, report_progress, quiet,
                                         inventory);
        },
        operation_error_source::sqlite, discovery_request_id);
}

void DesktopService::preview_files(const QStringList &paths) {
    if (paths.isEmpty() || !begin_catalog_preview("files"))
        return;
    enqueue(
        "files", [paths, cancelled = discovery_cancelled](Manager &worker) { worker.preview_files(paths, cancelled); },
        operation_error_source::platform, discovery_request_id);
}

discovery_sources DesktopService::enabled_sources() const {
    const bool system = settings.value("sources/registry", true).toBool();
    const bool user = settings.value("sources/start_menu", true).toBool();
    return {system, user, settings.value("discovery/folders").toStringList(), system || user};
}

void DesktopService::start_discovery_watch() {
    if (discovery_watch || application_paths::startup_check())
        return;
    qRegisterMetaType<discovery_groups>();
    discovery_watch = new DiscoveryWatch(watch_stop);
    discovery_watch->moveToThread(&discovery_thread);
    connect(&discovery_thread, &QThread::finished, discovery_watch, &QObject::deleteLater);
    connect(discovery_watch, &DiscoveryWatch::changed, this, [this](quint64 revision, discovery_groups groups) {
        discovery_inbox.changed(revision, groups);
        discovery_resume.start();
    });
    discovery_resume.setSingleShot(true);
    discovery_resume.setInterval(0);
    connect(&discovery_resume, &QTimer::timeout, this, &DesktopService::resume_discovery_watch);
    const auto resume = [this] { discovery_resume.start(); };
    connect(this, &DesktopService::catalog_write_finished, this, resume);
    connect(this, &DesktopService::discovery_changed, this, resume);
    connect(this, &DesktopService::profile_state_changed, this, &DesktopService::refresh_discovery_watch);
    connect(this, &DesktopService::catalog_changed, this, &DesktopService::refresh_discovery_watch);
    connect(this, &DesktopService::appearance_changed, this, &DesktopService::refresh_discovery_watch);
    discovery_thread.setObjectName("application_sources");
    discovery_thread.start(QThread::LowPriority);
    refresh_discovery_watch();
}

void DesktopService::refresh_discovery_watch() {
    if (!discovery_watch || watch_stop->load())
        return;
    if (is_discovering() && is_scan_preview() &&
        ((scan_auto_remove && !automatic_removals(settings)) ||
         (scan_cleanup && !settings.value("sources/remove_unavailable_without_icons", true).toBool()))) {
        discovery_inbox.changed(discovery_inbox.revision(), scan_sources.groups());
        cancel_discovery();
    }
    const bool active = is_ready() && !restart_pending && settings.value("onboarding/completed", false).toBool();
    const auto sources = active ? enabled_sources() : discovery_sources{};
    if (sources != watched_sources || watch_initialized != active) {
        const bool changed = watch_initialized;
        watch_initialized = active;
        if (changed && is_discovering() && is_scan_preview() && !discovery_cancelled->additions_only)
            cancel_discovery();
        watched_sources = sources;
        auto saved = active ? settings.value("discovery/deferred").toStringList() : QStringList{};
        saved.removeIf([&](const QString &token) {
            return !sources.groups().testFlag(token.startsWith('g') ? discovery_group::games
                                                                    : discovery_group::applications);
        });
        const auto revision = discovery_inbox.reset(saved, changed && active);
        emit discovery_inbox_changed();
        if (!active)
            request_invitations = false;
        QMetaObject::invokeMethod(
            discovery_watch, [watch = discovery_watch, revision, sources] { watch->configure(revision, sources); },
            Qt::QueuedConnection);
        if (active && !startup_inventory_pending) {
            baseline_pending = !changed;
            discovery_inbox.changed(revision, sources.groups());
        }
    }
    discovery_resume.start();
}

void DesktopService::set_discovery_game_active(const bool running) {
    if (game_active == running)
        return;
    game_active = running;
    discovery_inbox.set_playing(running);
    if (discovery_watch)
        discovery_resume.start();
}

void DesktopService::save_discovery_inbox() {
    if (restart_pending || !discovery_watch)
        return;
    settings.setValue("discovery/deferred", discovery_inbox.pending().values());
    if (!profile_settings::sync(settings))
        notify(QCoreApplication::translate("Fora.Deck", "Could not save the settings file."));
    emit discovery_inbox_changed();
}

void DesktopService::review_discovery_inbox() {
    if (!discovery_inbox.reviewable().isEmpty() && !restart_pending) {
        request_invitations = true;
        discovery_resume.start();
    }
}

void DesktopService::resume_discovery_watch() {
    const bool busy = !is_ready() || profile_busy() || restart_pending || saving_catalog() || is_discovering() ||
                      startup_inventory_pending;
    const auto groups = discovery_inbox.take_changes(busy);
    if (busy)
        return;
    if (groups && watched_sources.groups()) {
        const auto origin = std::exchange(baseline_pending, false) ? scan_origin::baseline : scan_origin::background;
        begin_discovery(true, false, origin, groups);
        return;
    }
    if (std::exchange(request_invitations, false) && !discovery_inbox.reviewable().isEmpty()) {
        begin_discovery(false, false, scan_origin::invitations, discovery_inbox.pending_groups());
        return;
    }
    if (const auto notice = discovery_inbox.take_notice())
        emit discovery_notice(notice.pending, notice.updated, notice.undo);
}

void DesktopService::recheck_discovery(const QVector<int> &rows, bool remember_exclusions) {
    reviewing = false;
    scan_progress.stage = QCoreApplication::translate("Fora.Deck", "Checking the selected applications…");
    emit discovery_progress_changed();
    auto *watcher = new QFutureWatcher<discovery_inventory>(this);
    connect(watcher, &QFutureWatcherBase::finished, this,
            [this, watcher, rows, remember_exclusions, control = discovery_cancelled] {
                watcher->deleteLater();
                if (control != discovery_cancelled || !is_discovering())
                    return;
                if (control->requested.load()) {
                    publish_result({discovery_request_id, preview_operation, operation_state::cancelled, {}});
                    return;
                }
                QVector<app_record> approved;
                for (const int row : rows)
                    if (row >= 0 && row < preview_records.size())
                        approved.append(preview_records.at(row));
                bool valid = false;
                try {
                    const auto fresh = watcher->result();
                    valid = approved.size() == rows.size() && DiscoveryInbox::revalidate(approved, fresh);
                    if (valid && pending_inventory) {
                        // A fresh shortcut can point to the successor of a versioned executable.
                        // Keep those records for verification only, never as new approvals.
                        pending_inventory->verified_sources = fresh.records;
                        const auto uncertain = [&](const app_record &record) {
                            return fresh.unsettled(record) ||
                                   fresh.incomplete_sources.contains(discovery_source_kind::programs) ||
                                   Application::discovery_incomplete_for(record, fresh.incomplete_sources);
                        };
                        pending_inventory->confirmed_removals.removeIf(uncertain);
                        pending_inventory->cleanup_candidates.removeIf(uncertain);
                        if (scan_auto_remove && !automatic_removals(settings))
                            pending_inventory->confirmed_removals.clear();
                        if (!settings.value("sources/remove_unavailable_without_icons", true).toBool())
                            pending_inventory->cleanup_candidates.clear();
                    }
                } catch (const std::exception &) {
                    // A failed refresh never authorizes an old command.
                }
                if (!valid) {
                    discovery_inbox.changed(discovery_inbox.revision(), scan_sources.groups());
                    publish_result({discovery_request_id, preview_operation, operation_state::cancelled, {}});
                    notify(QCoreApplication::translate(
                        "Fora.Deck", "The applications changed or became unavailable. Review them again."));
                    return;
                }
                for (qsizetype i = 0; i < rows.size(); ++i)
                    preview_records[rows.at(i)] = approved.at(i);
                commit_catalog_preview(rows, remember_exclusions, import_conflict_policy::skip, false);
            });
    watcher->setFuture(QtConcurrent::run(&discovery_pool, [sources = scan_sources, control = discovery_cancelled] {
        return Application::discover(sources, control->requested);
    }));
}

void DesktopService::discover(const bool at_startup) {
    begin_discovery(at_startup, false,
                    at_startup && game_active && discovery_watch ? scan_origin::background : scan_origin::regular);
}

void DesktopService::begin_discovery(const bool at_startup, const bool additions_only, const scan_origin origin,
                                     const discovery_groups groups) {
    if (is_discovering() || !is_ready() || profile_busy() || restart_pending)
        return;
    auto sources = enabled_sources().restricted(groups);
    if (additions_only)
        sources.folders.clear();
    if (!sources.groups() && !at_startup) {
        notify(QCoreApplication::translate("Fora.Deck", "Select discovery sources in the library settings."));
        return;
    }
    if (!begin_catalog_preview("discover", at_startup))
        return;
    current_scan = origin;
    scan_sources = sources;
    scan_auto_remove = automatic_removals(settings);
    scan_cleanup = settings.value("sources/remove_unavailable_without_icons", true).toBool();
    discovery_cancelled->additions_only = additions_only;
    discovery_cancelled->background = origin == scan_origin::background || origin == scan_origin::baseline;
    discovery_cancelled->separate_launches = !additions_only && discovery_watch;
    discovery_cancelled->checked = sources.groups();
    scan_progress = {-1, 0, 0, QCoreApplication::translate("Fora.Deck", "Preparing the application list…")};
    emit discovery_changed();
    // Updates from both worker threads reach the UI only when the percentage or stage changes.
    const std::function<void(const discovery_progress &)> report_progress =
        [this, cancelled = discovery_cancelled, last_percent = -2,
         last_stage = QString{}](const discovery_progress &progress) mutable {
            if (progress.percent == last_percent && progress.stage == last_stage)
                return;
            last_percent = progress.percent;
            last_stage = progress.stage;
            QMetaObject::invokeMethod(
                this,
                [this, cancelled, progress] {
                    if (!is_discovering() || cancelled != discovery_cancelled || cancelled->requested.load() ||
                        progress.percent < scan_progress.percent)
                        return;
                    scan_progress = progress;
                    emit discovery_progress_changed();
                },
                Qt::QueuedConnection);
        };
    auto *watcher = new QFutureWatcher<discovery_inventory>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
        try {
            auto result = watcher->result();
            incomplete_sources = result.incomplete_sources;
            if (discovery_watch && !discovery_cancelled->requested.load() && !discovery_cancelled->additions_only &&
                (!result.missing_targets.isEmpty() || !incomplete_sources.isEmpty())) {
                QMetaObject::invokeMethod(
                    discovery_watch,
                    [watch = discovery_watch, revision = discovery_inbox.revision(), groups = scan_sources.groups()] {
                        watch->retry_incomplete(revision, groups);
                    },
                    Qt::QueuedConnection);
            }
            // Unchecked providers cannot supply evidence of an uninstall.
            {
                if (!scan_sources.system)
                    result.incomplete_sources.unite({discovery_source_kind::windows_registry,
                                                     discovery_source_kind::windows_apps,
                                                     discovery_source_kind::xdg_system});
                if (!scan_sources.user)
                    result.incomplete_sources.unite(
                        {discovery_source_kind::start_menu, discovery_source_kind::xdg_user});
            }
            if (discovery_cancelled->requested.load()) {
                const auto message = discovery_summary(
                    0, result.issues,
                    QCoreApplication::translate("Fora.Deck", "Scan cancelled; changes were not saved."));
                scan_report = discovery_details(message, result.issues);
                emit discovery_report_changed();
                publish_result({discovery_request_id, "discover", operation_state::cancelled, {}});
                if (!startup_scan)
                    notify(message);
                watcher->deleteLater();
                return;
            }
            const bool remove_without_icons =
                current_scan == scan_origin::regular && !discovery_cancelled->additions_only && !is_scenario_active() &&
                scan_cleanup && settings.value("sources/remove_unavailable_without_icons", true).toBool();
            enqueue(
                "discover",
                [inventory = std::move(result), cancelled = discovery_cancelled, remove_without_icons](
                    Manager &worker) { worker.review_inventory(inventory, cancelled, remove_without_icons); },
                operation_error_source::filesystem, discovery_request_id);
        } catch (const DiscoveryCancelled &) {
            const auto message = discovery_summary(
                0, {}, QCoreApplication::translate("Fora.Deck", "Scan cancelled; changes were not saved."));
            scan_report = message;
            emit discovery_report_changed();
            publish_result({discovery_request_id, "discover", operation_state::cancelled, {}});
            if (!startup_scan)
                notify(message);
        } catch (const std::exception &error) {
            const QVector<discovery_issue> issues{{"Discovery", QString::fromUtf8(error.what())}};
            const auto message = discovery_summary(
                0, issues, QCoreApplication::translate("Fora.Deck", "Scan failed; changes were not saved."));
            scan_report = discovery_details(message, issues);
            emit discovery_report_changed();
            publish_result({discovery_request_id,
                            "discover",
                            operation_state::error,
                            {message, QString::fromUtf8(error.what()), operation_error_source::platform}});
        }
        watcher->deleteLater();
    });
    watcher->setFuture(QtConcurrent::run(&discovery_pool, [sources, cancelled = discovery_cancelled, report_progress] {
        return Application::discover(sources, cancelled->requested, report_progress);
    }));
}

void DesktopService::cancel_discovery() {
    if (!can_cancel_discovery())
        return;
    auto expected = discovery_phase::running;
    if (!discovery_cancelled->phase.compare_exchange_strong(expected, discovery_phase::cancelling))
        return;
    discovery_cancelled->requested.store(true);
    if (reviewing) {
        reviewing = false;
        preview_records.clear();
        missing_records.clear();
        reviewing_missing = false;
        scan_report = discovery_details(
            is_scan_preview() ? QCoreApplication::translate("Fora.Deck", "Scan cancelled; changes were not saved.")
                              : QCoreApplication::translate("Fora.Deck", "Import cancelled; changes were not saved."),
            preview_issues);
        emit discovery_report_changed();
        publish_result({discovery_request_id, preview_operation, operation_state::cancelled, {}});
        return;
    }
    scan_progress.stage = QCoreApplication::translate("Fora.Deck", "Stopping the scan…");
    emit discovery_progress_changed();
    if (!startup_scan)
        notify(QCoreApplication::translate("Fora.Deck", "Stopping application discovery…"));
}

void DesktopService::export_catalog(const QString &path) {
    enqueue(
        "export",
        [path, settings_path = settings.fileName()](Manager &worker) { worker.export_catalog(path, settings_path); },
        operation_error_source::filesystem);
}

void DesktopService::import_catalog(const QString &path) {
    if (!begin_catalog_preview("import"))
        return;
    enqueue(
        "import", [path](Manager &worker) { worker.import_catalog(path); }, operation_error_source::filesystem,
        discovery_request_id);
}

void DesktopService::clear_history() {
    enqueue("history", [](Manager &worker) { worker.clear_history(); });
}

void DesktopService::record_file_use(const QString &path) {
    if (!is_ready() || profile_busy() || restart_pending)
        return;
    enqueue("history", [path](Manager &worker) {
        worker.store->record_file_use(path);
        worker.refresh();
    });
}

void DesktopService::notify(const QString &text) {
    emit message(text);
}

bool DesktopService::safe_mode() const {
    return QCoreApplication::arguments().contains("--safe-mode");
}

QString DesktopService::diagnostics_text() const {
    const auto mode = application_paths::portable_mode() ? QCoreApplication::translate("Fora.Deck", "Portable")
                                                         : QCoreApplication::translate("Fora.Deck", "Installed");
    QString text = QCoreApplication::translate("Fora.Deck", "Product version: %1\nSchema version: %2 (supported: "
                                                            "%3)\nDatabase: %4\nSettings: %5\nMode: %6\nSafe mode: %7")
                       .arg(QCoreApplication::applicationVersion())
                       .arg(current_schema_version)
                       .arg(foradeck::profile_schema_version)
                       .arg(QDir::toNativeSeparators(library_file), QDir::toNativeSeparators(settings.fileName()), mode,
                            safe_mode() ? QCoreApplication::translate("Fora.Deck", "Yes")
                                        : QCoreApplication::translate("Fora.Deck", "No"));
    if (last_failure.source != operation_error_source::none)
        text += QCoreApplication::translate("Fora.Deck", "\nLast error (source %1): %2\nTechnical reason: %3")
                    .arg(operation_source_name(last_failure.source))
                    .arg(last_failure.user_message, last_failure.technical_reason);
    return text;
}

quint64 DesktopService::backup_profile(const QString &path) {
    if (workspaces->active() || workspaces->capturing()) {
        notify(QCoreApplication::translate("Workspaces", "Finish the workspace operation first."));
        return 0;
    }
    if (path.isEmpty() || profile_busy() || is_discovering() || is_scenario_active()) {
        notify(QCoreApplication::translate(
            "Fora.Deck", "Wait for the current profile operation or stop the scan and scenario first."));
        return 0;
    }
    const auto settings_ok = profile_settings::sync(settings);
    return enqueue(
        "profile_backup",
        [path, database_path = library_file, settings_path = settings.fileName(), settings_ok](Manager &worker) {
            worker.backup_profile(path, database_path, settings_path, settings_ok);
        },
        operation_error_source::filesystem);
}

quint64 DesktopService::preview_profile(const QString &path) {
    if (workspaces->active() || workspaces->capturing()) {
        notify(QCoreApplication::translate("Workspaces", "Finish the workspace operation first."));
        return 0;
    }
    if (path.isEmpty() || profile_busy())
        return 0;
    if (is_discovering() || is_scenario_active()) {
        notify(QCoreApplication::translate(
            "Fora.Deck", "Wait for the current profile operation or stop the scan and scenario first."));
        return 0;
    }
    return enqueue(
        "profile_preview", [path](Manager &worker) { worker.preview_profile(path); },
        operation_error_source::filesystem);
}

quint64 DesktopService::restore_profile(const QString &path, const QByteArray &fingerprint) {
    if (workspaces->active() || workspaces->capturing()) {
        notify(QCoreApplication::translate("Workspaces", "Finish the workspace operation first."));
        return 0;
    }
    if (path.isEmpty() || profile_busy() || is_opening() || is_discovering() || is_scenario_active() ||
        !launching.isEmpty() || GithubTokenStore::pending_changes(settings)) {
        notify(QCoreApplication::translate(
            "Fora.Deck", "Wait for the current profile operation or stop the scan and scenario first."));
        return 0;
    }
    // A restore may repair malformed preferences, but needs a writable destination.
    const auto settings_ok = profile_settings::sync(settings) || settings.status() == QSettings::FormatError;
    const auto library_id = begin_operation("library");
    const auto db_path = library_file;
    files->models()->cancel();
    files->configure(file_search_mode::off, {}, {}, {false, approved_content_folders()});
    return enqueue(
        "profile_restore",
        [path, fingerprint, database_path = db_path, settings_path = settings.fileName(), settings_ok, library_id,
         old_autostart = settings.value("behavior/autostart", false).toBool()](Manager &worker) {
            worker.restore_profile(path, database_path, settings_path, fingerprint, settings_ok, library_id,
                                   old_autostart);
        },
        operation_error_source::filesystem);
}

quint64 DesktopService::export_diagnostics(const QString &path) {
    // Только служебные поля: произвольные настройки, сообщения и причины ошибок могут содержать секреты.
    const auto report =
        QJsonDocument(QJsonObject{{"format", 1},
                                  {"application_version", QCoreApplication::applicationVersion()},
                                  {"schema_version", current_schema_version},
                                  {"supported_schema_version", foradeck::profile_schema_version},
                                  {"database_path", library_file},
                                  {"settings_path", settings.fileName()},
                                  {"mode", application_paths::portable_mode() ? "portable" : "installed"},
                                  {"safe_mode", safe_mode()},
                                  {"library_state", static_cast<int>(library_status)},
                                  {"last_error_source", operation_source_name(last_failure.source)},
                                  {"has_error", last_failure.source != operation_error_source::none}})
            .toJson();
    return enqueue(
        "diagnostics",
        [path, report, settings_path = settings.fileName()](Manager &worker) {
            worker.export_diagnostics(path, report, settings_path);
        },
        operation_error_source::filesystem);
}

quint64 DesktopService::preview_paths(const QString &old_root, const QString &new_root,
                                      const std::function<bool(const path_relocation &)> &transferred) {
    if (workspaces->active() || workspaces->capturing()) {
        notify(QCoreApplication::translate("Workspaces", "Finish the workspace operation first."));
        return 0;
    }
    if (profile_busy() || restart_pending || is_discovering() || is_scenario_active() || !launching.isEmpty()) {
        notify(QCoreApplication::translate(
            "Fora.Deck", "Wait for the current profile operation or stop the scan and scenario first."));
        return 0;
    }
    return enqueue("profile_paths_preview", [old_root, new_root, transferred](Manager &worker) {
        worker.preview_paths(old_root, new_root, transferred);
    });
}

quint64 DesktopService::recover_paths(const QVector<path_relocation> &changes,
                                      const std::function<bool(const path_relocation &)> &transferred) {
    if (workspaces->active() || workspaces->capturing()) {
        notify(QCoreApplication::translate("Workspaces", "Finish the workspace operation first."));
        return 0;
    }
    if (profile_busy() || restart_pending || is_discovering() || is_scenario_active() || !launching.isEmpty()) {
        notify(QCoreApplication::translate(
            "Fora.Deck", "Wait for the current profile operation or stop the scan and scenario first."));
        return 0;
    }
    return enqueue("profile_paths_recovery",
                   [changes, transferred](Manager &worker) { worker.recover_paths(changes, transferred); });
}

bool DesktopService::reset_settings() {
    if (workspaces->active() || workspaces->capturing()) {
        notify(QCoreApplication::translate("Workspaces", "Finish the workspace operation first."));
        return false;
    }
    if (!is_ready() || profile_busy() || restart_pending || is_discovering() || is_scenario_active() ||
        !launching.isEmpty() || pending_shortcut_request || GithubTokenStore::pending_changes(settings) ||
        updates.is_busy()) {
        notify(QCoreApplication::translate("Fora.Deck", "Finish current operations before resetting settings."));
        return false;
    }
    if (!profile_settings::sync(settings)) {
        notify(QCoreApplication::translate("Fora.Deck", "Could not save the settings file."));
        return false;
    }
    QVariantMap previous;
    for (const auto &key : settings.allKeys())
        previous.insert(key, settings.value(key));
    const bool autostart = settings.value("behavior/autostart", false).toBool();
    QString error;
    if (autostart && !desktop_platform::set_autostart(false, error)) {
        notify(error);
        return false;
    }
    settings.clear();
    // Credentials belong to the system store and are managed separately from preferences.
    for (const auto *key : {profile_settings::token_marker, profile_settings::previous_token_profile}) {
        if (previous.contains(key))
            settings.setValue(key, previous.value(key));
    }
    settings.setValue("onboarding/completed", true);
    settings.setValue(profile_settings::plugin_cleanup_pending, true);
    for (const auto *key : {"files/saved", "files/saved_volumes", "files/metadata"})
        if (previous.contains(key))
            settings.setValue(key, previous.value(key));
    if (!profile_settings::sync(settings)) {
        settings.clear();
        for (auto it = previous.cbegin(); it != previous.cend(); ++it)
            settings.setValue(it.key(), it.value());
        profile_settings::sync(settings);
        if (autostart && !desktop_platform::set_autostart(true, error))
            notify(error);
        notify(QCoreApplication::translate("Fora.Deck", "Could not save the settings file."));
        return false;
    }
    ++*catalog_profile_revision;
    restart_pending = true;
    files->models()->cancel();
    files->configure(file_search_mode::off);
    GithubTokenStore::lock_profile(settings, true);
    emit profile_state_changed();
    notify(QCoreApplication::translate(
        "Fora.Deck", "Settings reset. Restart Fora.Deck to apply the defaults. Your catalog was kept."));
    return true;
}

void DesktopService::restart_application() {
    if (profile_busy())
        return;
    try {
        QProcess process;
        const auto image = application_paths::appimage_file();
        const auto program = image.isEmpty() ? QCoreApplication::applicationFilePath() : image;
        process.setProgram(program);
        process.setWorkingDirectory(QFileInfo(program).absolutePath());
        process.setArguments(foradeck::restart_arguments(QCoreApplication::arguments().mid(1)));
#ifdef Q_OS_LINUX
        if (!image.isEmpty()) {
            // The running AppImage's mount may disappear when this process exits.
            process.setProcessEnvironment(Application::environment());
        }
#endif
        if (process.startDetached()) {
            QCoreApplication::quit();
            return;
        }
    } catch (const std::exception &error) {
        qWarning("%s", error.what());
    }
    notify(QCoreApplication::translate("Fora.Deck", "Could not restart Fora.Deck. Close and open it manually."));
}

namespace {
QString shortcut_target_key(const bool scenario, const qint64 id) {
    return (scenario ? QStringLiteral("scenario/") : QStringLiteral("application/")) + QString::number(id);
}

QMap<QString, QString> builtin_shortcut_defaults() {
    return {{"shortcuts/global", desktop_platform::default_global_shortcut()},
            {"shortcuts/overlay", desktop_platform::default_overlay_shortcut()},
            {"shortcuts/search", "Ctrl+K"},
            {"shortcuts/settings", "Ctrl+,"},
            {"shortcuts/add", "Ctrl+N"},
            {"shortcuts/launch", "Return"},
            {"shortcuts/new_instance", "Ctrl+Return"},
            {"shortcuts/open_folder", "Alt+Return"},
            {"shortcuts/copy_path", "Ctrl+Shift+C"},
            {"shortcuts/remove", "Delete"}};
}

QList<QKeySequence> shortcut_aliases(const QKeySequence &sequence) {
    if (sequence.isEmpty())
        return {};
    QList<QKeySequence> result{sequence};
    if (sequence.count() == 1) {
        const auto key = sequence[0];
        if (key.key() == Qt::Key_Return || key.key() == Qt::Key_Enter)
            result.append(QKeySequence(QKeyCombination(key.keyboardModifiers(),
                                                       key.key() == Qt::Key_Return ? Qt::Key_Enter : Qt::Key_Return)));
    }
    return result;
}

QSet<QString> reserved_shortcut_sequences() {
    QSet<QString> result;
    const auto add = [&](const QKeySequence &sequence) {
        result.insert(sequence.toString(QKeySequence::PortableText));
    };
    add(QKeySequence(Qt::Key_Escape));
    add(QKeySequence(Qt::Key_Tab));
    add(QKeySequence(Qt::Key_Backtab));
    for (const auto key : {Qt::Key_Up, Qt::Key_Down, Qt::Key_Left, Qt::Key_Right, Qt::Key_Home, Qt::Key_End,
                           Qt::Key_PageUp, Qt::Key_PageDown})
        for (const auto modifiers : {Qt::KeyboardModifiers{}, Qt::KeyboardModifiers(Qt::ShiftModifier),
                                     Qt::KeyboardModifiers(Qt::ControlModifier),
                                     Qt::KeyboardModifiers(Qt::ControlModifier | Qt::ShiftModifier)})
            add(QKeySequence(QKeyCombination(modifiers, key)));
    for (const auto key : {QKeySequence::Copy, QKeySequence::Cut, QKeySequence::Paste, QKeySequence::Undo,
                           QKeySequence::Redo, QKeySequence::SelectAll})
        for (const auto &sequence : QKeySequence::keyBindings(key))
            add(sequence);
    return result;
}
}

QKeySequence DesktopService::target_shortcut(const bool scenario, const qint64 id) const {
    const auto key = shortcut_target_key(scenario, id);
    if (pending_shortcut_request && key == pending_shortcut_key)
        return registered_target_shortcuts.value(key);
    for (const auto &binding : snapshot.target_shortcuts)
        if (binding.scenario == scenario && binding.target_id == id)
            return QKeySequence::fromString(binding.sequence, QKeySequence::PortableText);
    return {};
}

bool DesktopService::validate_shortcut_configuration(const QVariantMap &values, const QString &ignore_target,
                                                     const QKeySequence &candidate, QString &error) const {
    auto sequences = reserved_shortcut_sequences();
    const auto add = [&](const QKeySequence &sequence) {
        if (sequence.isEmpty())
            return true;
        if (sequence.count() != 1 || sequence[0].key() == Qt::Key_unknown) {
            error = QCoreApplication::translate("Fora.Deck", "Use a single key combination.");
            return false;
        }
        const auto aliases = shortcut_aliases(sequence);
        for (const auto &alias : aliases)
            if (sequences.contains(alias.toString(QKeySequence::PortableText))) {
                error =
                    QCoreApplication::translate("Fora.Deck", "The shortcut %1 is already assigned to another action "
                                                             "or reserved for text editing and search.")
                        .arg(sequence.toString(QKeySequence::NativeText));
                return false;
            }
        for (const auto &alias : aliases)
            sequences.insert(alias.toString(QKeySequence::PortableText));
        return true;
    };
    const auto defaults = builtin_shortcut_defaults();
    for (auto it = defaults.cbegin(); it != defaults.cend(); ++it) {
        const auto value = values.contains(it.key()) ? values.value(it.key()) : settings.value(it.key(), it.value());
        if (!add(QKeySequence::fromString(value.toString(), QKeySequence::PortableText)))
            return false;
    }
    QSet<QString> visited;
    for (const auto &binding : snapshot.target_shortcuts) {
        const auto key = shortcut_target_key(binding.scenario, binding.target_id);
        visited.insert(key);
        const auto sequence = pending_shortcut_request && key == pending_shortcut_key
                                  ? registered_target_shortcuts.value(key)
                                  : QKeySequence::fromString(binding.sequence, QKeySequence::PortableText);
        if (key != ignore_target && !add(sequence))
            return false;
    }
    // A newly assigned shortcut may not have reached the catalog worker yet.
    if (pending_shortcut_request && !visited.contains(pending_shortcut_key) && pending_shortcut_key != ignore_target &&
        !add(registered_target_shortcuts.value(pending_shortcut_key)))
        return false;
    if (pending_shortcut_request && !previous_target_shortcut.isEmpty() &&
        previous_target_shortcut != registered_target_shortcuts.value(pending_shortcut_key) &&
        !add(previous_target_shortcut))
        return false;
    return add(candidate);
}

bool DesktopService::validate_shortcuts(const QVariantMap &values, QString &error) const {
    return validate_shortcut_configuration(values, {}, {}, error);
}

bool DesktopService::validate_target_shortcut(const bool scenario, const qint64 id, const QKeySequence &sequence,
                                              QString &error) const {
    if (!sequence.isEmpty()) {
        if (sequence.count() != 1) {
            error = QCoreApplication::translate("Fora.Deck", "Use a single key combination.");
            return false;
        }
        const auto combination = sequence[0];
        const auto key = combination.key();
        if (!((key >= Qt::Key_A && key <= Qt::Key_Z) || (key >= Qt::Key_0 && key <= Qt::Key_9) ||
              (key >= Qt::Key_F1 && key <= Qt::Key_F24) || key == Qt::Key_Space)) {
            error = QCoreApplication::translate("Fora.Deck", "Use a letter, digit, F1–F24, or Space.");
            return false;
        }
        const auto modifiers = combination.keyboardModifiers();
        if (!(modifiers & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) ||
            (modifiers & ~(Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier | Qt::ShiftModifier))) {
            error = QCoreApplication::translate("Fora.Deck", "Add Ctrl, Alt, or Super to the global shortcut.");
            return false;
        }
    }
    return validate_shortcut_configuration({}, shortcut_target_key(scenario, id), sequence, error);
}

bool DesktopService::set_target_shortcut(const bool scenario, const qint64 id, const QKeySequence &sequence,
                                         QString &error, const std::shared_ptr<std::atomic_bool> &active) {
    if (!is_ready() || profile_busy() || restart_pending || pending_shortcut_request) {
        error = QCoreApplication::translate("Fora.Deck", "Wait for the current library operation to finish.");
        return false;
    }
    const auto exists = scenario ? std::any_of(snapshot.scenarios.cbegin(), snapshot.scenarios.cend(),
                                               [id](const auto &record) { return record.id == id; })
                                 : model.find(id) != nullptr;
    if (id <= 0 || !exists) {
        error = QCoreApplication::translate("Fora.Deck", "The shortcut target no longer exists.");
        return false;
    }
    if (!validate_target_shortcut(scenario, id, sequence, error))
        return false;
    const auto previous = target_shortcut(scenario, id);
    const auto key = shortcut_target_key(scenario, id);
    if (previous == sequence && (sequence.isEmpty() || registered_target_shortcuts.value(key) == sequence))
        return true;
    auto candidate = std::make_unique<GlobalHotkey>(key);
    connect(candidate.get(), &GlobalHotkey::registration_failed, this,
            [this, key, source = candidate.get()](const QString &message) {
                shortcut_registration_failed(source, key, message);
            });
    connect(candidate.get(), &GlobalHotkey::activated, this, [this, key, source = candidate.get(), scenario, id] {
        const auto current = target_hotkeys.find(key);
        if (!is_ready() || profile_busy() || restart_pending || current == target_hotkeys.end() ||
            current->second.get() != source)
            return;
        if (scenario)
            run_scenario(id);
        else
            launch(id);
    });
    if (!candidate->set_sequence(sequence, error))
        return false;
    previous_refused_target_shortcut = refused_target_shortcuts.value(key);
    previous_target_shortcut_error =
        previous_refused_target_shortcut.isEmpty() ? QString{} : target_shortcut_errors.value(key);
    refused_target_shortcuts.remove(key);
    target_shortcut_errors.remove(key);
    previous_target_hotkey = std::move(target_hotkeys[key]);
    target_hotkeys[key] = std::move(candidate);
    previous_target_shortcut = registered_target_shortcuts.value(key);
    pending_shortcut_key = key;
    registered_target_shortcuts.insert(key, sequence);
    pending_shortcut_request = begin_operation("target_shortcut");
    enqueue(
        "target_shortcut",
        [scenario, id, text = sequence.toString(QKeySequence::PortableText), active](Manager &manager) {
            if (active && !active->load())
                throw DiscoveryCancelled();
            manager.store->save_target_shortcut(scenario, id, text);
            manager.refresh();
        },
        operation_error_source::sqlite, pending_shortcut_request);
    emit target_shortcuts_changed();
    return true;
}

void DesktopService::shortcut_registration_failed(GlobalHotkey *const source, const QString &key,
                                                  const QString &message) {
    // An old registration can fail while retained for a pending database rollback.
    // Keep that failure with the old instance instead of poisoning its replacement.
    if (pending_shortcut_key == key && source == previous_target_hotkey.get()) {
        previous_target_shortcut_error = message;
        return;
    }
    const auto current = target_hotkeys.find(key);
    if (current == target_hotkeys.end() || current->second.get() != source)
        return;
    refused_target_shortcuts.insert(key, registered_target_shortcuts.value(key));
    registered_target_shortcuts.remove(key);
    target_shortcut_errors.insert(key, message);
    notify(message);
    emit target_shortcuts_changed();
}

void DesktopService::sync_target_hotkeys() {
    if (pending_shortcut_request)
        return;
    QSet<QString> desired;
    for (const auto &binding : snapshot.target_shortcuts)
        desired.insert(shortcut_target_key(binding.scenario, binding.target_id));
    for (auto it = target_hotkeys.begin(); it != target_hotkeys.end();) {
        if (!desired.contains(it->first)) {
            registered_target_shortcuts.remove(it->first);
            target_shortcut_errors.remove(it->first);
            refused_target_shortcuts.remove(it->first);
            it = target_hotkeys.erase(it);
        } else {
            ++it;
        }
    }
    for (const auto &binding : snapshot.target_shortcuts) {
        const auto key = shortcut_target_key(binding.scenario, binding.target_id);
        const auto sequence = QKeySequence::fromString(binding.sequence, QKeySequence::PortableText);
        // A refusal stays inactive until an explicit save, changed binding, or application restart.
        // Catalog/theme refreshes must not reopen compositor permission dialogs.
        if (refused_target_shortcuts.contains(key) && refused_target_shortcuts.value(key) == sequence)
            continue;
        if (refused_target_shortcuts.remove(key))
            target_shortcut_errors.remove(key);
        if (target_hotkeys.contains(key) && target_hotkeys.at(key) &&
            registered_target_shortcuts.value(key) == sequence)
            continue;
        QString error;
        const auto report_error = [&](const QString &text) {
            const auto signature = binding.sequence + QChar::Null + text;
            if (target_shortcut_errors.value(key) != signature) {
                target_shortcut_errors.insert(key, signature);
                notify(text);
            }
        };
        if (!validate_target_shortcut(binding.scenario, binding.target_id, sequence, error)) {
            report_error(error);
            continue;
        }
        auto &hotkey = target_hotkeys[key];
        if (!hotkey) {
            hotkey = std::make_unique<GlobalHotkey>(key);
            connect(hotkey.get(), &GlobalHotkey::registration_failed, this,
                    [this, key, source = hotkey.get()](const QString &message) {
                        shortcut_registration_failed(source, key, message);
                    });
            connect(hotkey.get(), &GlobalHotkey::activated, this,
                    [this, key, source = hotkey.get(), scenario = binding.scenario, id = binding.target_id] {
                        const auto current = target_hotkeys.find(key);
                        if (!is_ready() || profile_busy() || restart_pending || current == target_hotkeys.end() ||
                            current->second.get() != source)
                            return;
                        if (scenario)
                            run_scenario(id);
                        else
                            launch(id);
                    });
        }
        if (hotkey->set_sequence(sequence, error)) {
            registered_target_shortcuts.insert(key, sequence);
            target_shortcut_errors.remove(key);
        } else {
            refused_target_shortcuts.insert(key, sequence);
            report_error(error);
        }
    }
    emit target_shortcuts_changed();
}

namespace {
QString launch_profile_key(const app_record &record) {
    return Application::target_kind(record) + QChar::Null + record.path;
}
constexpr qsizetype launch_profile_cache_limit = 64;
}

QVector<launch_profile> DesktopService::launch_profiles(const app_record &record) {
    const auto modes = Application::launch_modes(record);
    if (modes.isEmpty())
        return {};
    const auto found = launch_profile_cache.constFind(launch_profile_key(record));
    if (found != launch_profile_cache.cend())
        return *found;
    queue_launch_profiles(record, true);
    return modes;
}

bool DesktopService::launch_profiles_pending(const app_record &record) const {
    const auto key = launch_profile_key(record);
    return active_launch_profile == key || pending_launch_profiles.contains(key);
}

void DesktopService::queue_launch_profiles(const app_record &record, const bool priority) {
    const auto key = launch_profile_key(record);
    if (launch_profile_cache.contains(key) || active_launch_profile == key)
        return;
    if (pending_launch_profiles.contains(key)) {
        if (priority) {
            launch_profile_queue.removeAll(key);
            launch_profile_queue.prepend(key);
        }
        return;
    }
    if (pending_launch_profiles.size() >= launch_profile_cache_limit) {
        if (!priority)
            return;
        pending_launch_profiles.remove(launch_profile_queue.takeLast());
    }
    pending_launch_profiles.insert(key, record);
    if (priority)
        launch_profile_queue.prepend(key);
    else
        launch_profile_queue.append(key);
    next_launch_profiles();
}

void DesktopService::next_launch_profiles() {
    if (!active_launch_profile.isEmpty() || launch_profile_queue.isEmpty())
        return;
    const auto key = launch_profile_queue.takeFirst();
    const auto record = pending_launch_profiles.take(key);
    active_launch_profile = key;
    auto *watcher = new QFutureWatcher<QVector<launch_profile>>(this);
    connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher, key, path = record.path] {
        auto profiles = watcher->result();
        watcher->deleteLater();
        // The GUI uses themed icons; profile image files remain on the worker side.
        for (auto &profile : profiles)
            profile.icon_path.clear();
        while (launch_profile_cache.size() >= launch_profile_cache_limit)
            launch_profile_cache.remove(launch_profile_order.takeFirst());
        launch_profile_cache.insert(key, std::move(profiles));
        launch_profile_order.append(key);
        active_launch_profile.clear();
        emit launch_profiles_changed(path);
        next_launch_profiles();
    });
    watcher->setFuture(QtConcurrent::run(&launch_profile_pool, [record] {
        try {
            return Application::launch_profiles(record);
        } catch (const std::exception &) {
            return Application::launch_modes(record);
        }
    }));
}

void DesktopService::warm_launch_profiles() {
    qsizetype count = 0;
    for (const auto &record : snapshot.applications) {
        if (Application::launch_modes(record).isEmpty())
            continue;
        queue_launch_profiles(record, false);
        if (++count >= launch_profile_cache_limit)
            break;
    }
}
