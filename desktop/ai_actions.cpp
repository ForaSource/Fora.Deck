#include <algorithm>
#include <QCryptographicHash>
#include <QDesktopServices>
#include <QDir>
#include <QFutureWatcher>
#include <QJsonDocument>
#include <QtConcurrentRun>
#include <QUuid>
#include <type_traits>

#include "ai_service.h"
#include "DesktopService.h"
#include "Manager.h"
#include "PluginManager.h"
#include "ProfileSettings.h"
#include "system_monitor.h"
#include "workspace_automation.h"
#include "WorkspaceCoordinator.h"

namespace ai = foradeck::ai;
namespace {
QJsonObject error(const QString &code) {
    return {{"code", code}};
}

QJsonObject status(const QString &value) {
    return {{"status", value}};
}

qint64 numeric_id(const QString &value) {
    const auto id = value.toLongLong();
    return id > 0 && QString::number(id) == value ? id : 0;
}

QStringList strings(const QJsonValue &value) {
    QStringList values;
    for (const auto &item : value.toArray())
        values.append(item.toString());
    return values;
}

QJsonValue filtered(QJsonValue value) {
    if (value.isString() && ai::contains_secret(value.toString()))
        return QJsonValue::Null;
    if (value.isObject()) {
        auto object = value.toObject();
        for (auto it = object.begin(); it != object.end(); ++it)
            it.value() = filtered(it.value());
        return object;
    }
    if (value.isArray()) {
        auto array = value.toArray();
        for (qsizetype i = 0; i < array.size(); ++i)
            array[i] = filtered(array.at(i));
        return array;
    }
    return value;
}

const workspace_record *workspace(const DesktopService &service, qint64 id) {
    const auto &items = service.catalog().workspaces;
    const auto found = std::ranges::find(items, id, &workspace_record::id);
    return found == items.cend() ? nullptr : &*found;
}

bool uses_controls(const workspace_record &space) {
    return std::ranges::any_of(
        space.items, [](const auto &item) { return item.enabled && item.condition && !item.condition->manual; });
}

template <typename Steps> QJsonArray launch_targets(const DesktopService &service, const Steps &steps) {
    QJsonArray targets;
    for (const auto &step : steps) {
        if (!step.enabled || !step.application_id)
            continue;
        if (const auto *app = service.model.find(step.application_id)) {
            QJsonObject target{{"id", QString::number(app->id)},
                               {"name", app->name},
                               {"path", app->path},
                               {"targetKind", app->target_kind},
                               {"configuration", QString::number(app->configuration_id)},
                               {"arguments", app->arguments},
                               {"directory", app->working_directory}};
            if constexpr (std::is_same_v<typename Steps::value_type, workspace_item>) {
                target.insert("profile", workspace_launch_profile(step, *app));
                if (step.browser_set)
                    target.insert("privateWindow", step.browser_set->private_window);
            } else {
                target.insert("profile",
                              step.launch_profile.isEmpty() ? app->default_launch_profile : step.launch_profile);
            }
            targets.append(target);
        }
    }
    return targets;
}

bool can_run(const workspace_record &space, const ai::policy &access) {
    if (uses_controls(space) && !access.allows("automation.invoke"))
        return false;
    for (const auto &item : space.items) {
        if (!item.enabled)
            continue;
        if (item.kind == workspace_item_kind::application && !access.allows("launch"))
            return false;
        if ((item.kind == workspace_item_kind::url || item.browser_set) && !access.allows("urls.open"))
            return false;
        if ((item.kind == workspace_item_kind::file || item.kind == workspace_item_kind::folder) &&
            !access.allows("files.open"))
            return false;
    }
    return true;
}

bool readable_profile(const ai::policy &access, const QString &profile) {
    // Firefox profile IDs embed an absolute path, even when the path field itself was omitted.
    return access.allows("arguments.read") &&
           (access.allows("paths") || (!profile.contains('/') && !profile.contains('\\')));
}

QJsonObject project_item(QJsonObject data, const ai::policy &access, const QStringList &fields,
                         const DesktopService &service) {
    data.remove("revision");
    const auto want = [&](const QString &field, const QString &grant) {
        return fields.contains(field) && access.allows(grant);
    };
    for (const auto *key :
         {"path", "installationDirectory", "workingDirectory", "iconPath", "executablePath", "targetKind"})
        if (!want(key, "paths"))
            data.remove(key);
    for (const auto *key : {"arguments", "defaultLaunchProfile"})
        if (!want(key, "arguments.read"))
            data.remove(key);
    if (!readable_profile(access, data.value("defaultLaunchProfile").toString()))
        data.remove("defaultLaunchProfile");
    if (!want("tags", "tags.read"))
        data.remove("tags");
    if (!want("query", "filters.read"))
        data.remove("query");
    if (!want("tag", "tags.read"))
        data.remove("tag");
    for (const auto *key : {"steps", "items"}) {
        const auto array = data.take(key);
        if (!array.isArray() || !want(key, "automation.read"))
            continue;
        auto items = array.toArray();
        const auto *space = workspace(service, numeric_id(data.value("id").toString()));
        for (qsizetype i = 0; i < items.size(); ++i) {
            auto item = items.at(i).toObject();
            if (!readable_profile(access, item.value("launchProfile").toString()))
                item.remove("launchProfile");
            if (!access.allows("apps.read"))
                item.remove("applicationId");
            if (!access.allows("titles") || (item.value("kind") == "application" && !access.allows("apps.read")))
                item.remove("displayName");
            if (!access.allows("urls")) {
                item.remove("browserSet");
                if (item.value("kind") == "url")
                    item.remove("target");
            }
            if (!access.allows("paths") && item.value("kind") != "url")
                item.remove("target");
            if (QLatin1String(key) == "items" && space && i < space->items.size()) {
                const auto &resource = space->items.at(i);
                item.insert("requiresReady", resource.requires_ready);
                if (resource.condition) {
                    auto condition = foradeck::workspace_condition_json(*resource.condition);
                    if (!access.allows("titles") || !access.allows("paths"))
                        condition = {{"mode", resource.condition->manual ? "manual" : "windows"},
                                     {"timeout_seconds", resource.condition->timeout_seconds}};
                    item.insert("condition", condition);
                }
            }
            items[i] = item;
        }
        data.insert(key, items);
    }
    return filtered(data).toObject();
}

QJsonObject preference_values(DesktopService &service) {
    const auto &settings = service.settings;
    return {{"theme", settings.value("appearance/theme", "dark").toString()},
            {"pluginTheme", settings.value("appearance/plugin_theme").toString()},
            {"overlayRows", settings.value("search/overlay_rows", 5).toInt()},
            {"relaunch", settings.value("behavior/relaunch", "activate").toString()},
            {"cpu", settings.value("monitoring/cpu", true).toBool()},
            {"memory", settings.value("monitoring/memory", true).toBool()},
            {"historyMinutes", settings.value("monitoring/history_minutes", 0).toInt()}};
}

bool valid_preferences(const QJsonObject &values, PluginManager *plugins, const ai::policy &access) {
    for (auto it = values.begin(); it != values.end(); ++it) {
        const auto key = it.key();
        const auto value = it.value();
        if (key == "theme" && (value == "light" || value == "dark" || value == "system"))
            continue;
        if (key == "pluginTheme" && access.allows("plugins.manage") && plugins && value.isString() &&
            (value.toString().isEmpty() || std::ranges::any_of(plugins->available_themes(), [&](const auto &theme) {
                 return theme.first == value.toString();
             })))
            continue;
        if (key == "overlayRows" && value.toInt() >= 3 && value.toInt() <= 10)
            continue;
        if (key == "relaunch" && (value == "activate" || value == "new"))
            continue;
        if ((key == "memory" || key == "cpu") && value.isBool())
            continue;
        if (key == "historyMinutes" && QList<int>{0, 5, 15, 60}.contains(value.toInt(-1)))
            continue;
        return false;
    }
    return !values.isEmpty();
}
}

void AiService::collection_request(const job &work, QJsonObject args) {
    const auto &entry = *work->entry;
    const auto &access = work->access;
    const auto name = entry.collection;
    const auto method = name + "." + entry.operation;
    const auto id = args.value("id").toString();
    const auto fields = strings(args.take("fields"));
    QSet<QString> grants{name + ".read"};
    QJsonObject params;
    if (!entry.write) {
        if (access.allows("tags.read"))
            grants.insert("catalog.tags.read");
        if (!fields.isEmpty())
            grants.insert(name + ".readSensitive");
        if (entry.operation == "list")
            params = {{"options", args}};
        else
            params = {{"id", id}};
    } else {
        const auto creating = entry.operation == "proposeCreate";
        const auto removing = entry.operation == "proposeRemove";
        const auto draft = args.value(creating ? "draft" : "patch").toObject();
        if (ai::contains_secret(QString::fromUtf8(QJsonDocument(draft).toJson(QJsonDocument::Compact))))
            return finish(work, error("sensitive_input"));
        if (!creating)
            params.insert("target", id);
        if (!removing)
            params.insert(creating ? "draft" : "patch", draft);
        if (name == "workspaces" && (removing || draft.contains("items"))) {
            if (const auto *space = workspace(service, numeric_id(id));
                space && !access.allows("automation.edit") &&
                std::ranges::any_of(space->items, [](const auto &item) { return item.condition.has_value(); }))
                return finish(work, error("permission_denied"));
            for (const auto &item : draft.value("items").toArray()) {
                const auto condition = item.toObject().value("condition").toObject();
                if (!condition.isEmpty() && condition.value("mode") != "manual" && !access.allows("automation.invoke"))
                    return finish(work, error("permission_denied"));
            }
        }
        if (entry.operation == "proposeRemove")
            grants.insert(name + ".remove");
        else
            grants.insert(name + ".edit");
        if (access.allows("tags.edit"))
            grants.insert("catalog.tags.edit");
        if (access.allows(name == "catalog.applications" ? "targets.edit" : "automation.edit"))
            grants.insert(name + ".changeTargets");
    }
    const auto approval = access.automatic && !entry.protected_action ? PluginCatalog::review::approved
                                                                      : PluginCatalog::review::assistant;
    catalog.submit(
        method, params, grants, work->active,
        [this, work, fields](const QJsonObject &reply) {
            if (reply.contains("error"))
                return finish(work, reply.value("error").toObject());
            auto result = reply.value("result").toObject();
            if (work->entry->operation == "list") {
                auto items = result.value("items").toArray();
                for (qsizetype i = 0; i < items.size(); ++i)
                    items[i] = project_item(items.at(i).toObject(), work->access, fields, service);
                result.insert("items", items);
            } else if (work->entry->operation == "get") {
                result = project_item(result, work->access, fields, service);
            }
            finish(work, result);
        },
        source(work->origin), approval);
}

void AiService::file_request(const job &work, const QJsonObject &args) {
    const auto name = work->entry->name;
    auto *files = service.files;
    if (!files)
        return finish(work, error("unavailable"));
    const auto identify = [this](const QString &path) {
        return QString::fromLatin1(QCryptographicHash::hash(file_salt + FileManager::saved_path_identity(path).toUtf8(),
                                                            QCryptographicHash::Sha256)
                                       .toHex());
    };
    auto paths = files->saved_path_keys().values();
    paths.sort();
    if (name == "foradeck_list_files") {
        const auto fields = strings(args.value("fields"));
        const auto offset = args.value("offset").toInt();
        const auto limit = args.value("limit").toInt(25);
        QJsonArray rows;
        int matched = 0;
        for (const auto &path : paths) {
            const auto title = QFileInfo(path).fileName();
            if (!title.contains(args.value("query").toString(), Qt::CaseInsensitive) || matched++ < offset)
                continue;
            if (rows.size() == limit)
                break;
            QJsonObject row{{"id", identify(path)}, {"name", title}, {"favorite", files->is_favorite(path)}};
            if (fields.contains("path") && work->access.allows("paths"))
                row.insert("path", path);
            if (fields.contains("tags") && work->access.allows("tags.read"))
                row.insert("tags", QJsonArray::fromStringList(files->tags_for(path)));
            rows.append(filtered(row));
        }
        return finish(work, {{"items", rows},
                             {"nextOffset", matched > offset + limit ? QJsonValue(offset + limit) : QJsonValue::Null}});
    }
    const bool adding = name == "foradeck_save_file";
    const auto found = std::ranges::find(paths, args.value("id").toString(), identify);
    if (!adding && found == paths.cend())
        return finish(work, error("stale_target"));
    const auto path = adding ? args.value("path").toString() : *found;
    if (!QDir::isAbsolutePath(path) || path.startsWith(':') || path.contains(QChar::Null))
        return finish(work, error("invalid_input"));
    const auto tags = files->tags_for(path);
    const auto favorite = files->is_favorite(path);
    auto details = args;
    details.insert("path", path);
    confirm(work, details, [this, work, files, path, adding, args, name, tags, favorite, identify] {
        if ((!adding && !files->saved_path_keys().contains(path)) || files->tags_for(path) != tags ||
            files->is_favorite(path) != favorite)
            return finish(work, error("stale_target"));
        if (name == "foradeck_open_file") {
            // Only a local user can approve an old link whose original drive is unknown.
            if (!files->saved_volume_bindings().contains(path))
                return finish(work, error("stale_target"));
            if (!files->can_open_match(path, {}, {}, false, 0, 0) ||
                !QDesktopServices::openUrl(QUrl::fromLocalFile(path)))
                return finish(work, error("open_failed"));
            service.record_file_use(path);
            return finish(work, status("accepted"));
        }
        if (name == "foradeck_edit_file") {
            const auto supplied = args.contains("tags") ? strings(args.value("tags")) : tags;
            const auto star = args.value("favorite").toBool(favorite);
            if ((args.contains("tags") && !work->access.allows("tags.edit")) ||
                !std::ranges::all_of(supplied, valid_tag_name))
                return finish(work, error("invalid_input"));
            const auto values = FileManager::normalized_tags(supplied);
            files->update_metadata(path, values, star);
            return finish(work, profile_settings::sync(service.settings) && files->tags_for(path) == values &&
                                        files->is_favorite(path) == star
                                    ? status("applied")
                                    : error("store_error"));
        }
        files->update_saved_files(
            {path}, adding, this,
            [this, work, path, files, adding, identify](file_save_result result) {
                if (!result.error.isEmpty() || !result.rejected.isEmpty() ||
                    files->saved_path_keys().contains(FileManager::saved_path_identity(path)) != adding)
                    return finish(work, error("store_error"));
                finish(work, {{"status", result.already_saved.isEmpty() ? "applied" : "already_saved"},
                              {"id", identify(path)}});
            },
            work->active);
    });
}

QJsonObject AiService::usage_summary(const QJsonObject &snapshot) {
    // Both recipients get the same aggregate sample. History and launch activity require separate grants.
    QJsonObject result;
    for (const auto *key :
         {"available", "timestamp_ms", "cpu_percent", "memory_bytes", "total_memory_bytes", "process_count", "gap"})
        result.insert(key, snapshot.value(key));
    return result;
}

void AiService::dispatch(const job &work, const QJsonObject &args) {
    if (!work->entry->collection.isEmpty())
        return collection_request(work, args);
    const auto &access = work->access;
    const auto action = work->entry->name.sliced(QStringView{u"foradeck_"}.size());
    const auto id_text = args.value("id").toString();
    const auto id = numeric_id(id_text);
    const auto offset = args.value("offset").toInt();
    const auto limit = args.value("limit").toInt(25);
    auto &runs = service.workspace_runs();
    const auto reply = [self = QPointer<AiService>(this), work](QJsonObject result) {
        if (self)
            self->finish(work, filtered(result).toObject());
    };
    const auto denied = [&] { reply(error("permission_denied")); };
    const auto invalid = [&] { reply(error("invalid_input")); };
    const auto stale = [reply] { reply(error("stale_target")); };
    if (action == "check_workspace") {
        const auto *space = workspace(service, id);
        if (!space)
            return stale();
        const auto targets = launch_targets(service, space->items);
        auto *watcher = new QFutureWatcher<QJsonObject>(this);
        connect(watcher, &QFutureWatcherBase::finished, this,
                [this, watcher, reply, stale, id, before = *space, targets] {
                    watcher->deleteLater();
                    const auto *now = workspace(service, id);
                    if (!now || *now != before || targets != launch_targets(service, now->items))
                        return stale();
                    reply(watcher->result());
                });
        watcher->setFuture(QtConcurrent::run(
            [space = *space, applications = service.catalog().applications, desktop = runs.desktop()] {
                return WorkspaceCoordinator::check_resources(space, applications, desktop);
            }));
        return;
    }
    if (action == "recheck_tabs") {
        const auto run = args.value("runId").toString();
        return confirm(work, args, [this, run, reply, stale] {
            auto &target = service.workspace_runs();
            if (!target.can_recheck_tabs() || target.capturing() || run != QString::number(target.run_id()) ||
                service.is_scenario_active() || !target.matches_catalog(service.catalog()))
                return stale();
            target.recheck_tabs();
            reply(status("checking"));
        });
    }
    if (action == "list_run_reports") {
        QJsonArray list;
        for (const auto &report : std::as_const(reports))
            list.append(report);
        return reply({{"reports", list}});
    }
    if (action == "get_run_report") {
        if (args.contains("runId") && args.value("runId") != QString::number(runs.run_id()))
            for (const auto &report : std::as_const(reports))
                if (report.value("run_id") == args.value("runId"))
                    return reply(report);
        if (!runs.run_id() || (args.contains("runId") && args.value("runId") != QString::number(runs.run_id())))
            return stale();
        auto report = runs.diagnostics();
        report.insert("active", runs.active());
        return reply(report);
    }
    if (action == "get_system_usage" || action == "get_running_apps" || action == "get_usage_history") {
        if (action == "get_usage_history")
            return reply(monitor.history(offset, limit, args.value("names").toBool()));
        const auto windows = args.value("windows").toBool();
        monitor.refresh(windows);
        return reply(action == "get_system_usage"
                         ? usage_summary(monitor.summary())
                         : monitor.running(offset, limit, windows, args.value("titles").toBool()));
    }
    if (action.endsWith("_window")) {
        const auto target = args.value("windowId").toString();
        if (target.isEmpty())
            return invalid();
        const auto call = [this, work, target, action, reply, stale] {
            auto guard = [self = QPointer<AiService>(this), work] { return self && self->current(work); };
            if (!monitor.request_action(target, action.section('_', 0, 0), &window, guard, reply, work->active))
                stale();
        };
        // Terminate has its own protected prompt after resolving the live process identity.
        if (action == "terminate_window")
            return call();
        const auto details = monitor.window_preview(target);
        if (details.isEmpty())
            return stale();
        return confirm(work, details, call);
    }
    if (action == "scenario_status") {
        QJsonArray rows;
        for (const auto &step : std::as_const(service.step_states))
            rows.append(step);
        return reply({{"active", service.is_scenario_active()},
                      {"checking", service.pending_scenario_id != 0},
                      {"outcome", static_cast<int>(service.scenario_status)},
                      {"steps", rows}});
    }
    if (action == "get_shortcut" || action == "set_shortcut") {
        const auto kind = args.value("kind").toString();
        const auto scenario = kind == "scenario";
        if ((!scenario && kind != "app") || !id)
            return invalid();
        const auto target_name = [this, scenario, id] {
            if (scenario) {
                const auto &items = service.catalog().scenarios;
                const auto it = std::ranges::find(items, id, &scenario_record::id);
                return it == items.cend() ? QString{} : it->name;
            }
            const auto *record = service.model.find(id);
            return record ? record->name : QString{};
        };
        const auto before = target_name();
        if (before.isEmpty())
            return stale();
        const auto previous = service.target_shortcut(scenario, id);
        if (action == "get_shortcut")
            return reply({{"sequence", previous.toString(QKeySequence::PortableText)}});
        const auto text = args.value("sequence").toString();
        const auto sequence = QKeySequence::fromString(text, QKeySequence::PortableText);
        if (text.size() > 128 || sequence.toString(QKeySequence::PortableText) != text)
            return invalid();
        auto preview = args;
        preview.insert("name", before);
        preview.insert("previous", previous.toString(QKeySequence::PortableText));
        return confirm(work, preview,
                       [this, work, reply, stale, sequence, id, scenario, previous, target_name, before] {
                           if (target_name() != before || service.target_shortcut(scenario, id) != previous)
                               return stale();
                           QString reason;
                           if (!service.set_target_shortcut(scenario, id, sequence, reason, work->active))
                               return reply(error("shortcut_unavailable"));
                           if (!service.pending_shortcut_request)
                               return reply(status("unchanged"));
                           wait_for_worker(work, service.pending_shortcut_request);
                       });
    }
    if (action == "refresh_availability")
        return confirm(work, args, [this, work] {
            const auto request = service.enqueue(
                "availability_refresh",
                [active = work->active](Manager &manager) {
                    if (!active->load())
                        throw DiscoveryCancelled();
                    manager.poll(true);
                },
                operation_error_source::platform);
            wait_for_worker(work, request);
        });
    if (action == "launch" || action == "list_launch_profiles" || action == "open_folder") {
        const auto *app = service.model.find(id);
        if (!app || !id)
            return stale();
        if (action == "open_folder") {
            return confirm(work, {{"app", app->name}, {"path", app->path}, {"directory", app->installation_directory}},
                           [this, work, id, stale, before = *app] {
                               const auto *now = service.model.find(id);
                               if (!now || now->path != before.path ||
                                   now->installation_directory != before.installation_directory)
                                   return stale();
                               wait_for_worker(work, service.request_application_folder(id, work->active));
                           });
        }
        if (action == "list_launch_profiles") {
            QJsonArray rows;
            for (const auto &item : service.launch_profiles(*app))
                if (readable_profile(access, item.id))
                    rows.append(QJsonObject{{"id", item.id}, {"name", item.name}, {"kind", item.kind}});
            return reply({{"profiles", rows}, {"status", rows.isEmpty() ? "unavailable_or_loading" : "ready"}});
        }
        const auto profile = args.value("profile").toString();
        if (args.contains("profile") && (profile.isEmpty() || !Application::valid_launch_profile_id(profile)))
            return invalid();
        one_shot_launch once{*app, {}, work->active};
        if (args.contains("arguments")) {
            once.arguments = strings(args.value("arguments"));
            try {
                (void)Application::with_arguments(*app, *once.arguments);
            } catch (const std::invalid_argument &) {
                return reply(error("unsupported_arguments"));
            }
        }
        auto details = args;
        details.insert("application", app->name);
        details.insert("path", app->path);
        details.insert("workingDirectory", app->working_directory);
        if (!once.arguments)
            details.insert("savedArguments", app->arguments);
        if (profile.isEmpty())
            details.insert("defaultLaunchProfile", app->default_launch_profile);
        const auto mode = args.value("newInstance").toBool() ? Application::launch_mode::new_instance
                          : once.arguments || !profile.isEmpty() ||
                                  service.settings.value("behavior/relaunch", "activate") != "activate"
                              ? Application::launch_mode::launch
                              : Application::launch_mode::activate;
        return confirm(work, details, [this, work, id, mode, profile, once] {
            wait_for_worker(work, service.request_launch_mode(id, mode, false, profile, once));
        });
    }
    if (action == "assign_tags") {
        auto tags = strings(args.value("tags"));
        const auto ids = strings(args.value("ids"));
        if (tags.isEmpty() || ids.isEmpty() || !std::ranges::all_of(tags, valid_tag_name))
            return invalid();
        QVector<qint64> selected;
        selected.reserve(ids.size());
        QJsonArray names;
        const bool preview = !access.automatic || work->entry->protected_action;
        QHash<qint64, app_record> before;
        before.reserve(ids.size());
        for (const auto &key : ids) {
            const auto *app = service.model.find(numeric_id(key));
            if (!app)
                return stale();
            if (before.contains(app->id))
                continue;
            selected.append(app->id);
            if (preview)
                names.append(QJsonObject{
                    {"id", key}, {"name", app->name}, {"currentTags", QJsonArray::fromStringList(app->tags)}});
            before.insert(app->id, *app);
        }
        if (work->origin == channel::mcp)
            work->targets = selected;
        return confirm(
            work, {{"applications", names}, {"addTags", args.value("tags")}}, [this, work, selected, before, tags] {
                const auto request =
                    service.enqueue("metadata", [active = work->active, selected, before, tags](Manager &manager) {
                        const auto check_active = [active] {
                            if (!active->load())
                                throw DiscoveryCancelled();
                        };
                        const auto validate = [&](const catalog_snapshot &snapshot) {
                            check_active();
                            qsizetype matched = 0;
                            for (const auto &app : snapshot.applications) {
                                const auto found = before.constFind(app.id);
                                if (found == before.cend())
                                    continue;
                                if (found->name != app.name || found->tags != app.tags ||
                                    found->configuration_id != app.configuration_id)
                                    throw DiscoveryCancelled();
                                ++matched;
                            }
                            if (matched != before.size())
                                throw DiscoveryCancelled();
                        };
                        manager.update_metadata(selected, tags, {}, -1, {validate, check_active});
                    });
                wait_for_worker(work, request);
            });
    }
    if (action == "undo_removal") {
        if (!service.can_undo_removal() || runs.active() || runs.capturing() || service.is_scenario_active())
            return stale();
        const auto before = service.catalog().applications;
        const auto last = service.last_removal_exclusions;
        return confirm(
            work, {{"effect", tr("Restore the last removed cards and their unchanged links in this session.")}},
            [this, work, before, last, stale] {
                if (!service.can_undo_removal() || service.last_removal_exclusions != last ||
                    service.workspace_runs().active() || service.workspace_runs().capturing() ||
                    service.is_scenario_active())
                    return stale();
                const auto request = service.enqueue("undo_removal", [active = work->active, before](Manager &manager) {
                    const auto guard = [active] {
                        if (!active->load())
                            throw DiscoveryCancelled();
                    };
                    manager.undo_removal(
                        {[&](const catalog_snapshot &now) {
                             if (before.size() != now.applications.size() ||
                                 !std::ranges::equal(before, now.applications, [](const auto &a, const auto &b) {
                                     return a.id == b.id && a.configuration_id == b.configuration_id;
                                 }))
                                 throw DiscoveryCancelled();
                             guard();
                         },
                         guard});
                });
                wait_for_worker(work, request);
            });
    }
    if (action == "run_workspace" || action == "login_workspace") {
        const auto *space = workspace(service, id);
        if (!space)
            return stale();
        if (!can_run(*space, access))
            return denied();
        const auto retry = numeric_id(args.value("itemId").toString());
        if (args.contains("itemId") && (!retry || !runs.can_retry(*space, retry)))
            return stale();
        if (action == "login_workspace" && !args.value("enabled").toBool() && login_workspace_id(service) != id)
            return stale();
        auto details = args;
        details.insert("workspace", space->name);
        details.insert("items", space->items.size());
        QJsonArray external;
        for (const auto &item : space->items) {
            if (!item.enabled || (retry && retry != item.id))
                continue;
            if (item.browser_set)
                external.append(QJsonObject{{"applicationId", QString::number(item.application_id)},
                                            {"urls", QJsonArray::fromStringList(item.browser_set->urls)},
                                            {"privateWindow", item.browser_set->private_window},
                                            {"afterReadiness", item.requires_ready}});
            else if (item.kind != workspace_item_kind::application)
                external.append(QJsonObject{{"target", item.target}, {"afterReadiness", item.requires_ready}});
        }
        if (!external.isEmpty())
            details.insert("externalResources", external);
        const auto before = *space;
        const auto targets = launch_targets(service, space->items);
        if (retry) {
            for (const auto &item : space->items)
                if (item.id == retry)
                    details.insert("targets", launch_targets(service, QList<workspace_item>{item}));
        } else {
            details.insert("targets", targets);
        }
        return confirm(work, details, [this, work, id, before, action, args, reply, stale, targets, retry] {
            const auto *live = workspace(service, id);
            if (!live || *live != before || !can_run(*live, work->access) ||
                launch_targets(service, live->items) != targets)
                return stale();
            if (action == "login_workspace") {
                if (!args.value("enabled").toBool() && login_workspace_id(service) != id)
                    return stale();
                const auto requested = args.value("enabled").toBool() ? id : 0;
                return reply(set_login_workspace(service, &window, requested, [this, work] { return current(work); }) &&
                                     login_workspace_id(service) == requested
                                 ? status("applied")
                                 : status("cancelled"));
            }
            const auto run = service.prepare_workspace(id, retry);
            if (!run)
                return reply(error("busy"));
            ai_run = run;
            run_channel = work->origin;
            reply({{"status", "preflight"}, {"runId", QString::number(run)}});
        });
    }
    if (action == "cancel_workspace") {
        const auto run = args.value("runId").toString();
        return confirm(work, args, [this, run, reply, stale] {
            auto &target = service.workspace_runs();
            if (!target.active() || run != QString::number(target.run_id()))
                return stale();
            target.cancel();
            reply(status("cancelled"));
        });
    }
    if (action == "run_scenario" || action == "cancel_scenario") {
        const auto &list = service.catalog().scenarios;
        const auto found = std::ranges::find(list, id, &scenario_record::id);
        if (found == list.cend())
            return stale();
        auto details = args;
        details.insert("scenario", found->name);
        const auto targets = launch_targets(service, found->steps);
        details.insert("targets", targets);
        return confirm(work, details, [this, work, id, action, before = *found, reply, stale, targets] {
            const auto &items = service.catalog().scenarios;
            const auto it = std::ranges::find(items, id, &scenario_record::id);
            if (it == items.cend() || it->name != before.name || launch_targets(service, it->steps) != targets ||
                it->steps != before.steps)
                return stale();
            if (action == "cancel_scenario") {
                const auto current_id =
                    service.pending_scenario_id ? service.pending_scenario_id : service.scenario_run_id();
                if (current_id != id || !service.is_scenario_active())
                    return stale();
                service.cancel_scenario();
                return reply(status("cancelled"));
            }
            if (service.is_scenario_active() || service.workspace_runs().active())
                return reply(error("busy"));
            ai_scenario = id;
            scenario_channel = work->origin;
            scenario_still_allowed = [this, work, before, targets] {
                const auto &scenarios = service.catalog().scenarios;
                const auto live = std::ranges::find(scenarios, before.id, &scenario_record::id);
                return current(work) && live != scenarios.cend() && live->name == before.name &&
                       live->steps == before.steps && launch_targets(service, live->steps) == targets;
            };
            service.scenario_authority = work->active;
            service.run_scenario(id);
            if (!service.is_scenario_active()) {
                service.scenario_authority.reset();
                ai_scenario = 0;
                scenario_still_allowed = {};
                return reply(error("unavailable"));
            }
            reply(status("preflight"));
        });
    }
    if (action == "discovery_status") {
        QJsonArray rows;
        int found = 0;
        if (service.is_scan_preview() && service.is_reviewing() && !service.is_removal_preview()) {
            for (const auto &app : service.catalog_preview()) {
                if (!app.name.contains(args.value("query").toString(), Qt::CaseInsensitive) || found++ < offset ||
                    rows.size() >= limit)
                    continue;
                QJsonObject item{{"name", app.name}};
                if (access.allows("paths")) {
                    item.insert("path", app.path);
                    item.insert("targetKind", Application::target_kind(app));
                }
                rows.append(item);
            }
        }
        return reply({{"active", service.is_discovering()},
                      {"reviewing", service.is_reviewing()},
                      {"items", rows},
                      {"total", found}});
    }
    if (action == "discover" || action == "cancel_discovery") {
        if (action == "cancel_discovery" && (!service.can_cancel_discovery() || !service.is_scan_preview()))
            return stale();
        if (action == "discover" && service.is_discovering())
            return reply(error("busy"));
        return confirm(work, args, [this, work, action, reply, stale, sequence = service.discovery_request_id] {
            if (sequence != service.discovery_request_id)
                return stale();
            if (action == "discover") {
                service.begin_discovery(false, true);
                if (service.is_discovering()) {
                    ai_scan = service.discovery_request_id;
                    scan_channel = work->origin;
                    if (!current(work))
                        service.cancel_discovery();
                }
                reply(service.is_discovering() ? status("scanning") : error("unavailable"));
            } else {
                if (!service.can_cancel_discovery())
                    return stale();
                service.cancel_discovery();
                reply(status("cancellation_requested"));
            }
        });
    }
    if (action.endsWith("_file") || action == "list_files")
        return file_request(work, args);
    if (action == "open_url") {
        const auto url = args.value("url").toString();
        if (!foradeck::valid_workspace_url(url) || ai::contains_secret(url))
            return invalid();
        return confirm(work, args, [reply, url] {
            reply(QDesktopServices::openUrl(QUrl(url, QUrl::StrictMode)) ? status("accepted") : error("open_failed"));
        });
    }
    if (action == "apply_filter") {
        const auto &filters = service.catalog().filters;
        const auto found = std::ranges::find(filters, id, &saved_filter::id);
        if (found == filters.cend())
            return stale();
        return confirm(work, {{"filter", found->name}, {"query", found->query}}, [this, before = *found, reply, stale] {
            const auto &items = service.catalog().filters;
            const auto live = std::ranges::find(items, before.id, &saved_filter::id);
            if (live == items.cend() || live->name != before.name || live->query != before.query ||
                live->section != before.section || live->tag != before.tag || live->sort_mode != before.sort_mode ||
                live->sort_order != before.sort_order || live->collection != before.collection)
                return stale();
            if (live->collection && (live->collection->paused || !service.files->is_enabled()))
                return reply(error("unavailable"));
            service.apply_filter(before);
            reply(status("applied"));
        });
    }
    if (action == "show") {
        const auto section = args.value("section").toString();
        if (!QStringList{"library", "favorites", "running", "workspaces", "scenarios", "my_files", "plugins",
                         "settings", "system_monitor", "tutorial", "welcome", "library_health", "update_settings",
                         "focus_search"}
                 .contains(section))
            return invalid();
        return confirm(work, args, [this, section, reply] {
            window.show();
            window.raise();
            if (!QStringList{"library", "favorites", "running", "workspaces", "scenarios", "my_files"}.contains(
                    section)) {
                auto *command = window.findChild<QAction *>(section, Qt::FindDirectChildrenOnly);
                if (!command || !command->isEnabled())
                    return reply(error("unavailable"));
                command->trigger();
            } else {
                service.navigate(section == "my_files" ? QStringLiteral("files") : section);
            }
            reply(status("shown"));
        });
    }
    auto *plugins = window.findChild<PluginManager *>(QString{}, Qt::FindDirectChildrenOnly);
    if (action == "get_settings") {
        auto values = preference_values(service);
        if (!access.allows("plugins.read"))
            values.remove("pluginTheme");
        return reply(values);
    }
    if (action == "set_settings") {
        const auto values = args.value("values").toObject();
        const auto previous = preference_values(service);
        if (!valid_preferences(values, plugins, access))
            return invalid();
        return confirm(
            work, {{"before", previous}, {"patch", values}}, [this, previous, values, plugins, work, reply, stale] {
                if (preference_values(service) != previous || !valid_preferences(values, plugins, work->access))
                    return stale();
                const QHash<QString, QString> keys{{"theme", "appearance/theme"},
                                                   {"pluginTheme", "appearance/plugin_theme"},
                                                   {"relaunch", "behavior/relaunch"},
                                                   {"overlayRows", "search/overlay_rows"},
                                                   {"cpu", "monitoring/cpu"},
                                                   {"memory", "monitoring/memory"},
                                                   {"historyMinutes", "monitoring/history_minutes"}};
                QVariantMap changes;
                for (auto it = values.begin(); it != values.end(); ++it)
                    changes.insert(keys.value(it.key()), it.value().toVariant());
                if (!profile_settings::apply_changes(service.settings, changes))
                    return reply(error("store_error"));
                // SystemMonitor applies retention on appearance_changed, after all preferences are durable.
                service.sync_process_monitoring();
                emit service.appearance_changed();
                reply(status("applied"));
            });
    }
    if (!plugins)
        return reply(error("unavailable"));
    const auto enabled = [plugins](const foradeck::plugin_package &package) {
        return plugins->approved(package) &&
               plugins->approvals.value(plugins->setting_key(package, "enabled")).toBool();
    };
    if (action == "list_plugins") {
        QJsonArray rows;
        for (const auto &package : std::as_const(plugins->packages))
            rows.append(QJsonObject{{"id", package.id},
                                    {"name", package.name},
                                    {"version", package.version},
                                    {"enabled", enabled(package)},
                                    {"native", package.kind == foradeck::plugin_kind::native}});
        return reply({{"items", rows}});
    }
    if (action == "list_market") {
        const auto &items = plugins->market.plugins();
        QJsonArray rows;
        const auto last = std::min<qsizetype>(items.size(), offset + limit);
        for (qsizetype i = offset; i < last; ++i) {
            const auto &item = items.at(i);
            rows.append(QJsonObject{{"id", item.package.id},
                                    {"name", item.package.name},
                                    {"author", item.author},
                                    {"version", item.package.version},
                                    {"installable", !item.read_only && !item.source_only()}});
        }
        return reply({{"items", rows},
                      {"busy", plugins->market.busy()},
                      {"total", items.size()},
                      {"loadError", !plugins->market.error().isEmpty()}});
    }
    if (action == "refresh_market")
        return confirm(work, {{"source", tr("Fora.Deck plugin market (GitHub)")}}, [plugins, reply] {
            if (plugins->market.busy())
                return reply(error("busy"));
            plugins->market.refresh();
            reply(status("refreshing"));
        });
    if (action == "install_plugin") {
        const auto &items = plugins->market.plugins();
        const auto found = std::ranges::find_if(items, [&](const auto &item) { return item.package.id == id_text; });
        if (found == items.cend() || found->read_only || found->source_only() || plugins->market.busy())
            return reply(error("market_unavailable"));
        const auto details = QJsonObject{{"id", id_text},
                                         {"author", found->author},
                                         {"version", found->package.version},
                                         {"name", found->package.name},
                                         {"native", found->package.kind == foradeck::plugin_kind::native},
                                         {"effect", tr("Download a verified package and install it disabled.")}};
        const auto guard = [this, self = QPointer<AiService>(this), plugins, work, id_text, manifest = found->manifest,
                            hashes = found->hashes] {
            if (!self || !current(work) || !plugins->can_install() ||
                std::ranges::any_of(plugins->packages, [&](const auto &item) { return item.id == id_text; }))
                return false;
            return std::ranges::any_of(plugins->market.plugins(), [&](const auto &item) {
                return item.package.id == id_text && !item.read_only && !item.source_only() &&
                       item.manifest == manifest && item.hashes == hashes;
            });
        };
        return confirm(work, details, [this, plugins, id_text, guard, stale, reply] {
            if (!guard() || plugins->market.busy())
                return stale();
            const auto subscription = std::make_shared<QMetaObject::Connection>();
            *subscription = connect(
                &plugins->market, &foradeck::PluginMarket::changed, this, [plugins, id_text, subscription, reply] {
                    if (plugins->market.busy())
                        return;
                    QObject::disconnect(*subscription);
                    const auto installed = std::ranges::any_of(plugins->packages, [&](const auto &item) {
                        return item.id == id_text && item.error.isEmpty() && !item.digest.isEmpty() &&
                               plugins->approvals.value(plugins->setting_key(item, "market_digest")).toByteArray() ==
                                   item.digest.toHex();
                    });
                    reply(installed ? status("installed_disabled") : error("install_failed"));
                });
            plugins->market_approval = guard;
            plugins->market.download(id_text);
        });
    }
    if (action == "set_plugin" || action == "uninstall_plugin") {
        const auto found = std::ranges::find(std::as_const(plugins->packages), id_text, &foradeck::plugin_package::id);
        if (found == plugins->packages.cend() || !found->error.isEmpty())
            return stale();
        auto details = args;
        details.insert("name", found->name);
        details.insert("version", found->version);
        return confirm(
            work, details,
            [this, work, plugins, package = *found, was = enabled(*found), enabled, args, reply, stale, action] {
                const auto guard = [this, work, plugins, &package, enabled, was] {
                    const auto &items = std::as_const(plugins->packages);
                    const auto live = std::ranges::find(items, package.id, &foradeck::plugin_package::id);
                    return current(work) && live != items.cend() && live->digest == package.digest &&
                           enabled(*live) == was;
                };
                if (!guard())
                    return stale();
                const bool removing = action == "uninstall_plugin";
                if (removing) {
                    if (plugins->approvals.value(plugins->setting_key(package, "market_digest")).toByteArray() !=
                            package.digest.toHex() ||
                        package.digest.isEmpty())
                        return reply(error("not_market_package"));
                }
                const auto wanted = args.value("enabled").toBool();
                const auto change =
                    removing ? plugins->uninstall(package, guard) : plugins->set_enabled(package.id, wanted, guard);
                if (!change.failed && !change.saved)
                    return reply(status("cancelled"));
                QJsonObject result{{"saved", change.saved}, {"running", change.running}, {"removed", change.removed}};
                if (change.failed || !change.saved)
                    result.insert("code", !change.saved ? "store_error" : "uninstall_failed");
                else
                    result.insert("status", removing                                        ? "removed"
                                            : package.kind == foradeck::plugin_kind::native ? "restart_required"
                                                                                            : "preference_saved");
                reply(result);
            });
    }
    reply(error("unknown_tool"));
}
