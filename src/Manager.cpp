#include <algorithm>
#include <limits>
#include <QDateTime>
#include <QElapsedTimer>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLoggingCategory>
#include <QSaveFile>
#include <QScopeGuard>
#include <QThread>
#include <stdexcept>

#include "LaunchArguments.h"
#include "Manager.h"

Q_LOGGING_CATEGORY(poll_log, "foradeck.poll", QtWarningMsg)

void Manager::initialize(const quint64 id) {
    try {
        if (monitor) {
            monitor->stop();
            delete monitor;
            monitor = nullptr;
        }
        if (database_path.isEmpty())
            database_path = path_text(Database::get_database_path());
        emit location_changed(database_path);
        store.reset();
        store = std::make_unique<Database>(database_path);
        store->consolidate_duplicate_applications();
        emit schema_changed(store->schema_version());
        emit first_run_loaded(store->is_first_run());
        refresh(true);
        monitor = new QTimer(this);
        monitor->setInterval(UsageHistory::interval_ms);
        connect(monitor, &QTimer::timeout, this, [this] { poll(); });
        monitor->start();
        emit result({id, "library", operation_state::ready, {}});
    } catch (const std::exception &error) {
        store.reset();
        sqlite3 *raw = nullptr;
        if (sqlite3_open_v2(database_path.toUtf8().constData(), &raw, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK) {
            try {
                emit schema_changed(foradeck::read_schema_version(raw));
            } catch (...) {
                // Повреждённая БД не должна скрывать исходную ошибку открытия.
            }
        }
        if (raw)
            sqlite3_close_v2(raw);
        emit result(
            {id, "library", operation_state::error, exception_error("library", error, operation_error_source::sqlite)});
    }
}

void Manager::restore(const quint64 id, const QString &path) {
    try {
        if (database_path.isEmpty())
            database_path = path_text(Database::get_database_path());
        store.reset();
        const auto preserved = Database::restore_backup(path, database_path);
        initialize(id);
        if (store)
            emit notification(
                preserved.isEmpty()
                    ? QCoreApplication::translate("Fora.Deck", "Library restored.")
                    : QCoreApplication::translate("Fora.Deck", "Library restored. Previous files: %1").arg(preserved));
    } catch (const std::exception &error) {
        emit result({id, "library", operation_state::error,
                     exception_error("library", error, operation_error_source::filesystem)});
    }
}

bool Manager::recover_package_updates() {
#ifdef Q_OS_WIN
    QSet<qint64> pending;
    auto changes = Application::windows_updates(catalog.applications, {}, pending);
    changes.removeIf([&](const path_relocation &change) {
        const auto record =
            std::ranges::find(std::as_const(catalog.applications), change.application_id, &app_record::id);
        return record == catalog.applications.cend() || last_running.contains(normalized_path(change.old_path)) ||
               Application::volume_unavailable(*record, known_volume_roots, verified_locations);
    });
    if (changes.isEmpty())
        return false;
    try {
        store->apply_relocation(changes);
    } catch (const std::exception &error) {
        // A concurrent update must not prevent the rest of the library from opening.
        emit result({next_request_id(), "recover_paths", operation_state::error,
                     exception_error("recover_paths", error, operation_error_source::filesystem)});
        return false;
    }
    catalog = store->read();
    emit notification(QCoreApplication::translate("Fora.Deck", "Application paths recovered: %1.").arg(changes.size()));
    return true;
#else
    return false;
#endif
}

void Manager::refresh(const bool check_updates) {
    catalog = store->read();
    if (check_updates)
        recover_package_updates();
    for (auto &record : catalog.applications) {
        record.running = last_running.contains(normalized_path(Application::process_path(record)));
    }
    emit loaded(catalog);
    poll(true);
}

void Manager::set_process_monitoring(const bool memory, const bool cpu) {
    if (monitor_memory == memory && monitor_cpu == cpu)
        return;
    monitor_memory = memory;
    monitor_cpu = cpu;
    previous_processes.clear();
    process_age.invalidate();
    if (store)
        poll(true);
}

void Manager::terminate_application(const qint64 id) {
    const auto found =
        std::ranges::find_if(std::as_const(catalog.applications), [id](const auto &record) { return record.id == id; });
    if (found == catalog.applications.cend())
        return;
    // Publish any partial termination even when another process denied access.
    const auto refresh_state = qScopeGuard([this] { poll(true); });
    Heartbeat::terminate_application(*found);
}

void Manager::poll(const bool force) {
    const bool measured = poll_log().isDebugEnabled();
    QElapsedTimer elapsed;
    if (measured)
        elapsed.start();
    const auto report = qScopeGuard([&] {
        if (measured)
            qCDebug(poll_log).nospace() << "poll records=" << catalog.applications.size()
                                        << " elapsed_us=" << elapsed.nsecsElapsed() / 1000 << " force=" << force;
    });
    const bool check_availability = force || availability_invalidated || !availability_age.isValid() ||
                                    availability_age.elapsed() >= availability_interval_ms;
    QSet<QString> unavailable = check_availability ? QSet<QString>{} : last_unavailable;
    QSet<QString> missing_volumes = check_availability ? QSet<QString>{} : last_missing_volumes;
    const auto previous_roots = known_volume_roots;
    bool locations_changed = false;
    const auto observe_location = [&](const QString &path) {
        if (!QFileInfo(path).isAbsolute() || !QFileInfo::exists(path))
            return;
        const QStorageInfo volume(path);
        if (!volume.isValid() || !volume.isReady() || volume.device().isEmpty())
            return;
        const QStringList location{normalized_path(volume.rootPath()), QString::fromLatin1(volume.device().toHex())};
        const auto key = normalized_path(path);
        // Do not replace a known mount with its surviving parent after a disk is disconnected.
        if (!verified_locations.contains(key)) {
            verified_locations.insert(key, location);
            locations_changed = true;
        }
    };
    bool capabilities_changed = false;
    auto paths = last_running;
    Heartbeat::process_snapshot processes;
    try {
        if (check_availability) {
            // Explicit polls also run inside cancellable scans and client requests. Only the timer
            // independently follows Windows package registrations while the library stays open.
            if (!force && store && recover_package_updates())
                emit loaded(catalog);
            // Share volume probes within this pass; removal checks read the current volume independently.
            QHash<QString, QStorageInfo> poll_volumes;
            for (auto &record : catalog.applications) {
                if (const auto error = Application::new_instance_error(record); error != record.new_instance_error) {
                    record.new_instance_error = error;
                    capabilities_changed = true;
                }
                record.available = Application::target_available(record);
                if (Application::file_target(record)) {
                    observe_location(record.path);
                    if (Application::target_kind(record) == "desktop")
                        observe_location(record.executable_path);
                } else if (Application::target_kind(record) == "steam") {
                    observe_location(record.installation_directory);
                    for (const auto &source : record.discovery_sources)
                        observe_location(source);
                    observe_location(record.discovery_source);
                }
                const bool file_target = Application::file_target(record);
                if (record.available && (file_target || Application::target_kind(record) == "steam")) {
                    const QStorageInfo volume(file_target ? record.path : record.installation_directory);
                    if (const auto root = QDir::fromNativeSeparators(volume.rootPath());
                        volume.isValid() && !root.isEmpty() && root != "/" && !known_volume_roots.contains(root))
                        known_volume_roots.append(root);
                }
                record.volume_unavailable =
                    !record.available &&
                    Application::volume_unavailable(record, known_volume_roots, verified_locations, &poll_volumes);
                if (!record.available) {
                    const auto key = file_target ? normalized_path(record.path) : Application::launch_key(record);
                    unavailable.insert(key);
                    if (record.volume_unavailable)
                        missing_volumes.insert(key);
                }
            }
            if (!availability_watcher) {
                availability_watcher = std::make_unique<QFileSystemWatcher>(this);
                connect(availability_watcher.get(), &QFileSystemWatcher::directoryChanged, this,
                        [this] { availability_invalidated = true; });
            }
            QSet<QString> watched;
            const auto watch_parent = [&](const QString &path) {
                if (watched.size() < availability_watch_limit && QFileInfo(path).isAbsolute()) {
                    const auto parent = QFileInfo(path).absolutePath();
                    if (QDir(parent).exists())
                        watched.insert(parent);
                }
            };
            // Parent directories observe deletion/recreation; mount parents observe many removable-volume events.
            for (const auto &root : known_volume_roots)
                watch_parent(root);
            for (const auto &record : catalog.applications) {
                watch_parent(Application::file_target(record) ? record.path : record.installation_directory);
                if (watched.size() >= availability_watch_limit)
                    break;
            }
            const auto previous = availability_watcher->directories();
            const QSet<QString> old(previous.cbegin(), previous.cend());
            const auto removed = (old - watched).values();
            const auto added = (watched - old).values();
            if (!removed.isEmpty())
                availability_watcher->removePaths(removed);
            if (!added.isEmpty())
                availability_watcher->addPaths(added);
            availability_invalidated = false;
            availability_age.restart();
        }
        processes = process_sampler(catalog.applications, monitor_memory, monitor_cpu);
        paths.clear();
        for (auto it = processes.cbegin(); it != processes.cend(); ++it)
            paths.insert(it.key());
        if (monitor_state == operation_state::error)
            emit result({monitor_request_id, "monitor", operation_state::ready, {}});
        monitor_state = operation_state::ready;
    } catch (const std::exception &error) {
        availability_invalidated = true;
        previous_processes.clear();
        process_age.invalidate();
        for (auto &record : catalog.applications) {
            record.cpu_percent = -1;
            record.memory_bytes = -1;
        }
        emit state_changed(catalog.applications);
        emit processes_sampled(QDateTime::currentMSecsSinceEpoch());
        if (monitor_state != operation_state::error) {
            monitor_request_id = ++*request_sequence;
            emit result({monitor_request_id, "monitor", operation_state::error,
                         exception_error("monitor", error, operation_error_source::platform)});
        }
        monitor_state = operation_state::error;
        return;
    }
    const auto seconds = process_age.isValid() ? double(process_age.nsecsElapsed()) / 1000000000.0 : 0.0;
    process_age.start();
    const auto processors = qMax(1, QThread::idealThreadCount());
    bool measurements_changed = false;
    QHash<QString, QPair<double, qint64>> measurements;
    for (auto it = processes.cbegin(); it != processes.cend(); ++it) {
        QHash<quint32, Heartbeat::process_sample> previous;
        for (const auto &sample : previous_processes.value(it.key()))
            previous.insert(sample.pid, sample);
        bool cpu_valid = monitor_cpu && seconds > 0;
        bool memory_valid = monitor_memory;
        double cpu_seconds = 0;
        qint64 memory_bytes = 0;
        for (const auto &sample : it.value()) {
            const auto old = previous.constFind(sample.pid);
            if (sample.cpu_seconds < 0 || !sample.start_time || old == previous.cend() ||
                sample.start_time != old->start_time || old->cpu_seconds < 0 || sample.cpu_seconds < old->cpu_seconds)
                cpu_valid = false;
            else
                cpu_seconds += sample.cpu_seconds - old->cpu_seconds;
            if (sample.memory_bytes < 0 || sample.memory_bytes > std::numeric_limits<qint64>::max() - memory_bytes)
                memory_valid = false;
            else
                memory_bytes += sample.memory_bytes;
        }
        measurements.insert(it.key(), {cpu_valid ? qBound(0.0, 100.0 * cpu_seconds / seconds / processors, 100.0) : -1,
                                       memory_valid ? memory_bytes : -1});
    }
    for (auto &record : catalog.applications) {
        const auto path = normalized_path(Application::process_path(record));
        record.running = paths.contains(path);
        const auto values = measurements.value(path, {-1, -1});
        measurements_changed =
            measurements_changed || record.cpu_percent != values.first || record.memory_bytes != values.second;
        record.cpu_percent = values.first;
        record.memory_bytes = values.second;
    }
    previous_processes = monitor_cpu ? std::move(processes) : Heartbeat::process_snapshot{};
    if (known_volume_roots != previous_roots)
        emit volumes_observed(known_volume_roots);
    if (locations_changed)
        emit locations_observed(verified_locations);
    if (force || capabilities_changed || measurements_changed || paths != last_running ||
        unavailable != last_unavailable || missing_volumes != last_missing_volumes) {
        last_running = paths;
        last_unavailable = unavailable;
        last_missing_volumes = missing_volumes;
        emit state_changed(catalog.applications);
    }
    // Flat traces need a timestamp even when none of the catalog values changed.
    emit processes_sampled(QDateTime::currentMSecsSinceEpoch());
}

void Manager::save_application(const app_record &record, const catalog_write_check &check) {
    const auto current = std::ranges::find_if(std::as_const(this->catalog.applications),
                                              [&](const app_record &item) { return item.id == record.id; });
    const auto kind = Application::target_kind(record);
    const bool changed = !record.id || (current != catalog.applications.cend() &&
                                        (current->path != record.path || Application::target_kind(*current) != kind));
    auto saved = record;
    const auto resolve = [&] {
        if (kind == "steam") {
            saved.discovery_sources.clear();
            saved.discovery_source.clear();
            Application::resolve_steam_application(saved, steam_roots);
        } else {
            const auto target = Application::resolve_application(record.path);
            if (kind == "desktop") {
                // Exec may be empty for D-Bus activation. Never replace the user's arguments or working directory.
                saved.executable_path = target.executable_path;
                saved.discovery_source = target.discovery_source;
                saved.discovery_sources = target.discovery_sources;
            }
        }
        Database::validate_application(saved);
    };
    auto guarded = check;
    if (changed && (Application::file_target(record) || kind == "steam")) {
        if (check.validate) {
            // Resolve an external draft only after the transactional permission and conflict check.
            guarded.validate = [validate = check.validate, &resolve](const catalog_snapshot &snapshot) {
                validate(snapshot);
                resolve();
            };
        } else {
            resolve();
        }
    }
    const auto id = this->store->save_application(saved, guarded);
    this->refresh();
    emit this->application_saved(this->request_id, id);
}

void Manager::resolve_application(const QString &path) {
    emit this->resolved(this->request_id, path, Application::resolve_application(path));
}

void Manager::remove_applications(const QVector<qint64> &ids, const bool remember, const catalog_write_check &check) {
    if (ids.isEmpty())
        return;
    QStringList dismissed;
    if (remember) {
        const QSet<qint64> selected(ids.cbegin(), ids.cend());
        for (const auto &record : this->store->read(false).applications)
            if (selected.contains(record.id))
                dismissed.append(Application::target_key(record));
    }
    this->store->remove_applications(ids, check);
    emit discovery_dismissed(dismissed);
    emit this->undo_changed(this->store->can_undo_removal());
    this->refresh();
}

void Manager::undo_removal(const catalog_write_check &check) {
    this->store->undo_removal(check);
    emit this->undo_changed(this->store->can_undo_removal());
    this->refresh();
    emit this->notification(QCoreApplication::translate("Fora.Deck", "Removed applications and links restored."));
}

void Manager::update_metadata(const QVector<qint64> &ids, const QStringList &add_tags, const QStringList &remove_tags,
                              const int favorite, const catalog_write_check &check) {
    this->store->update_metadata(ids, add_tags, remove_tags, favorite, check);
    this->refresh();
}

void Manager::save_filter(const saved_filter &record, const catalog_write_check &check) {
    this->store->save_filter(record, check);
    this->refresh();
}

void Manager::remove_filter(const qint64 id, const catalog_write_check &check) {
    this->store->remove_filter(id, check);
    this->refresh();
}

void Manager::save_tag(const QString &old_name, const QString &new_name, const catalog_write_check &check) {
    this->store->save_tag(old_name, new_name, check);
    emit this->tag_renamed(old_name, new_name);
    this->refresh();
}

void Manager::remove_tag(const QString &name, const catalog_write_check &check) {
    this->store->remove_tag(name, check);
    emit this->tag_renamed(name, {});
    this->refresh();
}

void Manager::save_workspace(const workspace_record &record, const catalog_write_check &check) {
    const auto id = store->save_workspace(record, check);
    refresh();
    emit workspace_saved(request_id, id);
}

void Manager::remove_workspace(const qint64 id, const catalog_write_check &check) {
    store->remove_workspace(id, check);
    refresh();
}

void Manager::save_scenario(const scenario_record &record, const catalog_write_check &check) {
    const auto id = this->store->save_scenario(record, check);
    this->refresh();
    emit this->scenario_saved(this->request_id, id);
}

void Manager::remove_scenario(const qint64 id, const catalog_write_check &check) {
    this->store->remove_scenario(id, check);
    this->refresh();
}

void Manager::export_catalog(const QString &path, const QString &settings_path) {
    ProfileBackup::validate_output_path(path, store ? store->path() : database_path, settings_path);
    const auto too_large = [] {
        return std::invalid_argument(
            QCoreApplication::translate("Fora.Deck",
                                        "The JSON catalog exceeds 32 MiB or 50000 applications. Export was not saved. "
                                        "Use a database backup for a larger library.")
                .toStdString());
    };
    if (this->catalog.applications.size() > catalog_limits::applications)
        throw too_large();
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        throw std::runtime_error(
            QCoreApplication::translate("Fora.Deck", "Could not open the export file.").toStdString());
    qint64 written = 0;
    const auto write = [&](const QByteArray &contents) {
        if (contents.size() > catalog_limits::json_bytes - written)
            throw too_large();
        if (file.write(contents) != contents.size())
            throw std::runtime_error(
                QCoreApplication::translate("Fora.Deck", "Could not save the export.").toStdString());
        written += contents.size();
    };
    write("{\"format\":1,\"applications\":[");
    bool first = true;
    for (const auto &record : this->catalog.applications) {
        try {
            Database::validate_application(record);
        } catch (const std::invalid_argument &error) {
            throw std::invalid_argument(QCoreApplication::translate("Fora.Deck", "Cannot export %1: %2")
                                            .arg(record.path, QString::fromUtf8(error.what()))
                                            .toStdString());
        }
        const auto contents = QJsonDocument(QJsonObject{{"name", record.name},
                                                        {"path", record.path},
                                                        {"target_kind", Application::target_kind(record)},
                                                        {"installation_directory", record.installation_directory},
                                                        {"executable_path", record.executable_path},
                                                        {"icon_path", record.icon_path},
                                                        {"arguments", record.arguments},
                                                        {"default_launch_profile", record.default_launch_profile},
                                                        {"working_directory", record.working_directory},
                                                        {"favorite", record.favorite},
                                                        {"tags", QJsonArray::fromStringList(record.tags)},
                                                        {"aliases", QJsonArray::fromStringList(record.aliases)}})
                                  .toJson(QJsonDocument::Compact);
        if (!first)
            write(",");
        first = false;
        write(contents);
    }
    write("]}\n");
    if (!file.commit())
        throw std::runtime_error(QCoreApplication::translate("Fora.Deck", "Could not save the export.").toStdString());
    emit this->notification(QCoreApplication::translate("Fora.Deck", "Library exported."));
}

void Manager::import_catalog(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        throw std::runtime_error(
            QCoreApplication::translate("Fora.Deck", "Could not read the import file.").toStdString());
    const auto contents = file.read(catalog_limits::json_bytes + 1);
    if (file.error() != QFileDevice::NoError)
        throw std::runtime_error(file.errorString().toStdString());
    this->error_source = operation_error_source::validation;
    if (contents.size() > catalog_limits::json_bytes)
        throw std::runtime_error(
            QCoreApplication::translate("Fora.Deck", "The JSON catalog exceeds 32 MiB. Import cancelled.")
                .toStdString());
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(contents, &error);
    if (error.error != QJsonParseError::NoError)
        throw std::runtime_error(
            QCoreApplication::translate("Fora.Deck", "JSON error at offset %1: %2. Import cancelled.")
                .arg(error.offset)
                .arg(error.errorString())
                .toStdString());
    const auto root = document.object();
    if (!document.isObject())
        throw std::runtime_error(
            QCoreApplication::translate("Fora.Deck", "Field root: expected a JSON object. Import cancelled.")
                .toStdString());
    if (!root.value("format").isDouble() || root.value("format").toDouble() != 1)
        throw std::runtime_error(
            QCoreApplication::translate("Fora.Deck", "Field format: only version 1 is supported. Import cancelled.")
                .toStdString());
    if (!root.value("applications").isArray())
        throw std::runtime_error(
            QCoreApplication::translate("Fora.Deck", "Field applications: expected an array. Import cancelled.")
                .toStdString());
    const auto applications = root.value("applications").toArray();
    if (applications.size() > catalog_limits::applications)
        throw std::runtime_error(
            QCoreApplication::translate("Fora.Deck", "The JSON catalog exceeds 50000 applications. Import cancelled.")
                .toStdString());
    QVector<app_record> records;
    for (const auto &value : applications) {
        const auto fail = [&](const QString &field, const QString &reason) {
            throw std::runtime_error(
                QCoreApplication::translate("Fora.Deck",
                                            "Record %1, field %2: %3. Import cancelled; changes were not saved.")
                    .arg(records.size() + 1)
                    .arg(field, reason)
                    .toStdString());
        };
        if (!value.isObject())
            fail("applications[]", QCoreApplication::translate("Fora.Deck", "expected an object"));
        const auto object = value.toObject();
        const auto text = [&](const QString &field, const bool required = false) {
            const auto item = object.value(field);
            if ((!item.isUndefined() || required) && !item.isString())
                fail(field, QCoreApplication::translate("Fora.Deck", "expected a string"));
            const auto result = item.toString();
            if (result.contains(QChar::Null))
                fail(field, QCoreApplication::translate("Fora.Deck", "null characters are not allowed"));
            return result;
        };
        app_record record;
        record.name = text("name", true).trimmed();
        record.path = QDir::fromNativeSeparators(text("path", true));
        record.target_kind = text("target_kind");
        record.installation_directory = text("installation_directory");
        record.executable_path = text("executable_path");
        record.icon_path = text("icon_path");
        record.arguments = text("arguments");
        record.default_launch_profile = text("default_launch_profile");
        record.working_directory = text("working_directory");
        if (object.contains("favorite") && !object.value("favorite").isBool())
            fail("favorite", QCoreApplication::translate("Fora.Deck", "expected a boolean"));
        record.favorite = object.value("favorite").toBool();
        if (object.contains("tags") && !object.value("tags").isArray())
            fail("tags", QCoreApplication::translate("Fora.Deck", "expected an array of strings"));
        const auto tags = object.value("tags").toArray();
        if (tags.size() > catalog_limits::tags_per_application)
            fail("tags", QCoreApplication::translate("Fora.Deck", "at most 256 tags are allowed"));
        qsizetype tag_index = 0;
        for (const auto &tag : tags) {
            const auto field = QString("tags[%1]").arg(++tag_index);
            if (!tag.isString())
                fail(field, QCoreApplication::translate("Fora.Deck", "expected a string"));
            const auto name = tag.toString().trimmed();
            if (!valid_tag_name(name))
                fail(field, QCoreApplication::translate("Fora.Deck", "a tag must contain 1 to 64 characters, without "
                                                                     "spaces, commas, #, or null characters"));
            record.tags.append(name);
        }
        record.tags.removeDuplicates();
        if (object.contains("aliases") && !object.value("aliases").isArray())
            fail("aliases", QCoreApplication::translate("Fora.Deck", "expected an array of strings"));
        const auto aliases = object.value("aliases").toArray();
        if (aliases.size() > 32)
            fail("aliases", QCoreApplication::translate(
                                "Fora.Deck", "Use up to 32 aliases, each on one line with up to 256 characters."));
        for (const auto &alias : aliases) {
            if (!alias.isString() || alias.toString().trimmed().isEmpty() || alias.toString().size() > 256 ||
                alias.toString().contains(QChar::Null) || alias.toString().contains('\n') ||
                alias.toString().contains('\r'))
                fail("aliases", QCoreApplication::translate(
                                    "Fora.Deck", "Use up to 32 aliases, each on one line with up to 256 characters."));
            if (const auto name = alias.toString().trimmed(); !record.aliases.contains(name, Qt::CaseInsensitive))
                record.aliases.append(name);
        }
        if (record.name.isEmpty() || record.name.size() > 256)
            fail("name", QCoreApplication::translate("Fora.Deck", "the name must contain 1 to 256 characters"));
#ifdef Q_OS_WIN
        if (Application::file_target(record) && QFileInfo(record.path).suffix().isEmpty())
            fail("path", QCoreApplication::translate("Fora.Deck", "a Windows target requires a filename extension"));
#endif
        if (!record.working_directory.isEmpty() && !QFileInfo(record.working_directory).isAbsolute())
            fail("working_directory",
                 QCoreApplication::translate("Fora.Deck", "expected an empty string or an absolute path"));
        try {
            Database::validate_application(record);
        } catch (const std::invalid_argument &error) {
            fail("application", QString::fromUtf8(error.what()));
        }
        records.append(std::move(record));
    }
    this->error_source = operation_error_source::sqlite;
    this->defer_result = true;
    emit this->preview_ready(this->request_id, records, {});
}

QStringList Manager::scenario_issues(const scenario_record &record, const QVector<app_record> &applications) {
    QStringList issues;
    QHash<QString, QString> checked_targets;
    bool enabled = false;
    for (qsizetype index = 0; index < record.steps.size(); ++index) {
        const auto &step = record.steps[index];
        if (!step.enabled)
            continue;
        enabled = true;
        QString reason;
        QString name;
        QString key;
        const auto found = std::find_if(applications.cbegin(), applications.cend(),
                                        [&](const auto &app) { return app.id == step.application_id; });
        try {
            if (found == applications.cend())
                throw std::invalid_argument(
                    QCoreApplication::translate("Fora.Deck", "Missing application").toStdString());
            name = found->name;
            if (step.delay_ms < 0)
                throw std::invalid_argument(
                    QCoreApplication::translate("Fora.Deck", "Invalid step delay").toStdString());
            const auto profile = step.launch_profile.isEmpty() ? found->default_launch_profile : step.launch_profile;
            key = QString::number(step.application_id) + ':' + profile;
            if (checked_targets.contains(key)) {
                reason = checked_targets.value(key);
                if (!reason.isEmpty())
                    issues.append(
                        QCoreApplication::translate("Fora.Deck", "Step %1 · %2: %3").arg(index + 1).arg(name, reason));
                continue;
            }
            const auto app = Application::with_launch_profile(*found, profile);
            Database::validate_application(app);
            if (!Application::target_available(app))
                throw std::invalid_argument(
                    QCoreApplication::translate("Fora.Deck", "The application file is unavailable.").toStdString());
            if (!app.working_directory.isEmpty() && !QFileInfo(app.working_directory).isDir())
                throw std::invalid_argument(
                    QCoreApplication::translate("Fora.Deck", "The working directory is unavailable.").toStdString());
#ifdef Q_OS_LINUX
            if (Application::file_target(app)) {
                (void)Application::resolve_application(app.path);
                const auto default_directory = Application::validate_desktop_launch(app);
                if (!default_directory.isEmpty() && !QFileInfo(default_directory).isDir())
                    throw std::invalid_argument(
                        QCoreApplication::translate("Fora.Deck", "The working directory is unavailable.")
                            .toStdString());
            }
            (void)foradeck::split_launch_arguments(app.arguments.toStdString());
#endif
        } catch (const std::exception &error) {
            reason = QString::fromUtf8(error.what());
        }
        if (!key.isEmpty())
            checked_targets.insert(key, reason);
        if (!reason.isEmpty())
            issues.append(QCoreApplication::translate("Fora.Deck", "Step %1 · %2: %3")
                              .arg(index + 1)
                              .arg(name.isEmpty() ? QString::number(step.application_id) : name, reason));
    }
    if (!enabled)
        issues.append(QCoreApplication::translate("Fora.Deck", "The scenario has no enabled applications."));
    return issues;
}

void Manager::clear_history() {
    this->store->clear_history();
    this->refresh();
    emit this->notification(QCoreApplication::translate("Fora.Deck", "Usage history cleared."));
}

void Manager::preview_profile(const QString &path) {
    emit this->profile_inspected(this->request_id, path, ProfileBackup::inspect(path));
}

void Manager::preview_paths(const QString &old_root, const QString &new_root,
                            const std::function<bool(const path_relocation &)> &transferred) {
    emit this->paths_inspected(this->request_id, this->store->preview_relocation(old_root, new_root, transferred));
}

void Manager::recover_paths(const QVector<path_relocation> &changes,
                            const std::function<bool(const path_relocation &)> &transferred) {
    this->store->apply_relocation(changes, transferred);
    this->refresh();
    emit this->notification(
        QCoreApplication::translate("Fora.Deck", "Application paths recovered: %1.").arg(changes.size()));
}

void Manager::launch_record(const qint64 id, const Application::launch_mode mode, const launch_context context,
                            const std::shared_ptr<std::atomic<quint64>> &token,
                            const std::function<qint64(const app_record &, Application::launch_mode)> &launch_action,
                            const QString &profile, const std::optional<workspace_browser_set> &browser_set,
                            const std::optional<one_shot_launch> &once) {
    const auto operation = context.origin == launch_origin::workspace ? "workspace_launch" : "launch";
    try {
        if (context.generation && token->load() != context.generation) {
            throw DiscoveryCancelled();
        }
        const auto it = std::find_if(this->catalog.applications.cbegin(), this->catalog.applications.cend(),
                                     [id](const auto &record) { return record.id == id; });
        if (it == this->catalog.applications.cend())
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck", "The application was not found in the library.")
                    .toStdString());
        if (context.origin == launch_origin::workspace && it->configuration_id != context.configuration_id)
            throw std::invalid_argument(
                QCoreApplication::translate("Workspaces", "Application configuration changed. Run preflight again.")
                    .toStdString());
        if (once) {
            if (!once->allowed || !once->allowed->load())
                throw DiscoveryCancelled();
            const auto &expected = once->expected;
            if (context.origin == launch_origin::workspace ||
                (context.origin == launch_origin::scenario && once->arguments) || browser_set ||
                mode == Application::launch_mode::elevated || expected.id != it->id ||
                expected.configuration_id != it->configuration_id || expected.target_id != it->target_id ||
                expected.installation_directory != it->installation_directory ||
                expected.executable_path != it->executable_path || expected.name != it->name ||
                expected.path != it->path || expected.target_kind != it->target_kind ||
                expected.arguments != it->arguments || expected.working_directory != it->working_directory ||
                expected.default_launch_profile != it->default_launch_profile)
                throw std::invalid_argument(
                    QCoreApplication::translate("Workspaces", "Application configuration changed. Run preflight again.")
                        .toStdString());
        }
        const auto selected_profile = profile.isEmpty() ? it->default_launch_profile : profile;
        const bool custom = once && once->arguments.has_value();
        const auto record =
            browser_set ? Application::with_workspace_browser_set(*it, profile, *browser_set)
                        : Application::with_launch_profile(
                              custom ? Application::with_arguments(*it, *once->arguments) : *it, selected_profile);
        if (custom && record.path.size() + record.arguments.size() + 4 > catalog_limits::text_length)
            throw std::invalid_argument("One-time command line is too long");
        const auto effective_mode =
            mode == Application::launch_mode::activate &&
                    (custom || (!selected_profile.isEmpty() && selected_profile != "configured") ||
                     Application::requires_fresh_launch(record))
                ? Application::launch_mode::launch
                : mode;
        if ((context.generation && token->load() != context.generation) || (once && !once->allowed->load()))
            throw DiscoveryCancelled();
        const auto process_id = launch_action(record, effective_mode);
        // A history write failure cannot roll back a successful launch.
        emit this->launched(id, {this->request_id, operation, operation_state::completed, {}}, context, process_id);
        if (mode == Application::launch_mode::activate_only)
            return;
        try {
            this->store->record_launch(id);
            this->refresh();
        } catch (const std::exception &error) {
            const auto reason = QString::fromUtf8(error.what());
            emit this->result(
                {this->next_request_id(),
                 "history",
                 operation_state::error,
                 {QCoreApplication::translate("Fora.Deck",
                                              "The application opened, but its launch history could not be saved: %1")
                      .arg(reason),
                  reason, operation_error_source::sqlite}});
        }
    } catch (const DiscoveryCancelled &) {
        emit this->launched(id, {this->request_id, operation, operation_state::cancelled, {}}, context);
        throw;
    } catch (const std::invalid_argument &error) {
        emit this->launched(id,
                            {this->request_id, operation, operation_state::error,
                             exception_error("launch", error, operation_error_source::validation)},
                            context);
        throw;
    } catch (const std::exception &error) {
        emit this->launched(id,
                            {this->request_id, operation, operation_state::error,
                             exception_error("launch", error, operation_error_source::platform)},
                            context);
        throw;
    }
}

void Manager::execute(const quint64 id, const QString &operation, const std::function<void(Manager &)> &task,
                      const operation_error_source source) {
    this->request_id = id;
    this->error_source = source;
    this->task_error = {};
    this->defer_result = false;
    try {
        if (!this->store && operation != "folder" && operation != "profile_preview" && operation != "profile_restore" &&
            operation != "diagnostics") {
            this->error_source = operation_error_source::library;
            throw std::runtime_error(
                QCoreApplication::translate(
                    "Fora.Deck", "The library is unavailable. Restart the application after resolving the error.")
                    .toStdString());
        }
        task(*this);
        if (!this->defer_result)
            emit this->result({id, operation, operation_state::completed, {}});
    } catch (const DiscoveryCancelled &) {
        emit this->result({id, operation, operation_state::cancelled, {}});
    } catch (const std::invalid_argument &error) {
        emit this->result({id, operation, operation_state::error,
                           exception_error(operation, error, operation_error_source::validation)});
    } catch (const std::exception &error) {
        emit this->result({id, operation, operation_state::error,
                           this->task_error.source == operation_error_source::none
                               ? exception_error(operation, error, this->error_source)
                               : this->task_error});
    }
}

void Manager::preview_files(const QStringList &paths, const std::shared_ptr<discovery_control> &cancelled) {
    QVector<app_record> records;
    QVector<discovery_issue> issues;
    for (const auto &path : paths) {
        if (cancelled->requested.load())
            throw DiscoveryCancelled();
        try {
            auto record = Application::resolve_application(path);
            Database::validate_application(record);
            records.append(std::move(record));
        } catch (const std::exception &error) {
            issues.append({path, QString::fromUtf8(error.what())});
        }
    }
    this->defer_result = true;
    emit this->preview_ready(this->request_id, records, issues);
}

bool Manager::cleanup_candidate(const app_record &record) const {
    if (record.available || record.volume_unavailable)
        return false;
    if (Application::target_kind(record) == "steam" &&
        !Application::definitely_removed(record, known_volume_roots, verified_locations))
        return false;
    const auto has_icon = QFileInfo(record.icon_path).isAbsolute()
                              ? !QImage(record.icon_path).isNull()
                              : QFileInfo(Application::process_path(record)).isFile();
    return !has_icon;
}

void Manager::review_inventory(const discovery_inventory &inventory,
                               const std::shared_ptr<discovery_control> &cancelled, const bool remove_without_icons) {
    const auto check_cancel = [&] {
        if (cancelled->phase.load() != discovery_phase::cancelling)
            return;
        emit discovery_report_ready(discovery_details(
            QCoreApplication::translate("Fora.Deck", "Scan cancelled; changes were not saved."), inventory.issues));
        throw DiscoveryCancelled();
    };
    check_cancel();
    poll(true);
    QSet<QString> found;
    QSet<QString> saved_configurations;
    QSet<QString> offered_targets;
    QSet<qint64> pending;
    QVector<path_relocation> updates;
#ifdef Q_OS_WIN
    if (!cancelled->additions_only && cancelled->checked.testFlag(discovery_group::applications) &&
        monitor_state == operation_state::ready)
        updates = Application::windows_updates(catalog.applications, inventory.records, pending);
#endif
    QSet<QString> updated_paths;
    for (const auto &change : std::as_const(updates))
        updated_paths.insert(normalized_path(change.new_path));
    QHash<QString, QSet<QString>> saved_sources;
    for (const auto &record : std::as_const(catalog.applications)) {
        const auto target = Application::target_key(record);
        saved_configurations.insert(Application::launch_key(record));
        offered_targets.insert(target);
        if (cancelled->separate_launches) {
            auto &sources = saved_sources[target];
            if (!record.discovery_source.isEmpty())
                sources.insert(normalized_path(record.discovery_source));
            for (const auto &source : record.discovery_sources)
                sources.insert(normalized_path(source));
        }
    }
    QSet<QString> offered_configurations;
    QVector<app_record> records;
    auto issues = inventory.issues;
    for (const auto &record : inventory.records) {
        check_cancel();
        const auto configuration = Application::launch_key(record);
        const auto target = Application::target_key(record);
        found.insert(configuration);
        if (Application::target_kind(record) == "executable" && updated_paths.contains(normalized_path(record.path)))
            continue;
        // A reinstalled shortcut can revert the launch arguments customized on its existing card.
        // A different shortcut to that target can legitimately represent another launch profile.
        const auto sources = saved_sources.constFind(target);
        const bool same_source =
            sources != saved_sources.cend() &&
            (record.discovery_source.isEmpty() ? record.arguments.isEmpty()
                                               : sources->contains(normalized_path(record.discovery_source)));
        // Keep exact matches for discovery metadata updates, even when the user has several variants.
        if (!offered_configurations.contains(configuration) &&
            ((cancelled->separate_launches && !same_source) || saved_configurations.contains(configuration) ||
             !offered_targets.contains(target))) {
            records.append(record);
            offered_targets.insert(target);
            offered_configurations.insert(configuration);
        } else {
            issues.append({record.discovery_source.isEmpty() ? record.path : record.discovery_source,
                           QCoreApplication::translate(
                               "Fora.Deck", "Another launch configuration for this target is already listed."),
                           discovery_issue_kind::duplicate});
        }
    }
    QVector<app_record> removed;
    QVector<app_record> cleanup;
    for (const auto &record : std::as_const(catalog.applications)) {
        if (cancelled->additions_only)
            break;
        check_cancel();
        const auto group =
            Application::target_kind(record) == "steam" ? discovery_group::games : discovery_group::applications;
        const bool manual = record.discovery_source.isEmpty() && record.discovery_sources.isEmpty() &&
                            group == discovery_group::applications && !cancelled->background;
        if ((!cancelled->checked.testFlag(group) && !manual) || inventory.unsettled(record) ||
            (group == discovery_group::applications &&
             inventory.incomplete_sources.contains(discovery_source_kind::programs)))
            continue;
        if (monitor_state != operation_state::ready || record.running || pending.contains(record.id) ||
            found.contains(Application::launch_key(record)) ||
            (!manual && Application::discovery_incomplete_for(record, inventory.incomplete_sources)))
            continue;
        if (remove_without_icons && !cancelled->background && cleanup_candidate(record)) {
            cleanup.append(record);
            continue;
        }
        auto candidate = record;
        candidate.removal_reason = Application::removal_reason(record, known_volume_roots, verified_locations);
        if (!candidate.removal_reason.isEmpty())
            removed.append(std::move(candidate));
    }
    check_cancel();
    defer_result = true;
    emit inventory_ready(request_id, records, removed, cleanup, issues, updates);
}

discovery_changes Manager::prepare_discovery_changes(const inventory_choices &inventory,
                                                     const discovery_control &control) {
    if (control.phase.load() == discovery_phase::cancelling)
        throw DiscoveryCancelled();
    if (control.additions_only)
        return {};
    poll(true);
    discovery_changes changes{inventory.records, {}};
    QSet<QString> found;
    for (const auto &record : inventory.records)
        found.insert(Application::launch_key(record));
    if (monitor_state != operation_state::ready)
        return changes;
    QHash<qint64, const app_record *> current;
    for (const auto &record : std::as_const(catalog.applications))
        current.insert(record.id, &record);
    QSet<qint64> pending;
#ifdef Q_OS_WIN
    // A package can finish installing while the user is reviewing other applications.
    QHash<qint64, QString> registered;
    if (!inventory.updates.isEmpty() || !inventory.confirmed_removals.isEmpty() ||
        !inventory.cleanup_candidates.isEmpty())
        for (const auto &update :
             Application::windows_updates(catalog.applications, inventory.verified_sources, pending))
            registered.insert(update.application_id, update.new_path);
#endif
    for (const auto &change : inventory.updates) {
        const auto *record = current.value(change.application_id);
        if (!record || record->running || record->available || record->path != change.old_path ||
            record->configuration_id != change.expected_configuration_id ||
            record->working_directory != change.old_directory || !regular_update_target(change.new_path) ||
            (!change.new_directory.isEmpty() && !QFileInfo(change.new_directory).isDir()) ||
            Application::volume_unavailable(*record, known_volume_roots, verified_locations))
            continue;
#ifdef Q_OS_WIN
        if (change.old_path.contains("/WindowsApps/", Qt::CaseInsensitive) &&
            registered.value(change.application_id) != change.new_path)
            continue;
#endif
        changes.updates.append(change);
    }
    const auto recheck = [&](const QVector<app_record> &candidates, const bool automatic) {
        for (const auto &before : candidates) {
            if (control.phase.load() == discovery_phase::cancelling)
                throw DiscoveryCancelled();
            const auto *record = current.value(before.id);
            const auto key = Application::launch_key(before);
            if (!record || record->running || pending.contains(before.id) || found.contains(key) ||
                Application::launch_key(*record) != key ||
                record->installation_directory != before.installation_directory ||
                record->executable_path != before.executable_path ||
                record->discovery_source != before.discovery_source)
                continue;
            // A volume can change after the catalog poll or while the review is open.
            const auto missing =
                automatic ? cleanup_candidate(*record) && !Application::target_available(*record) &&
                                !Application::volume_unavailable(*record, known_volume_roots, verified_locations)
                          : Application::definitely_removed(*record, known_volume_roots, verified_locations);
            if (missing)
                changes.removals.append(record->id);
        }
    };
    recheck(inventory.confirmed_removals, false);
    recheck(inventory.cleanup_candidates, true);
    return changes;
}

#ifdef Q_OS_LINUX
namespace {
QString local_desktop_executable(const QString &path) {
    // Imported cards can refer to an unavailable drive or a different machine.
    const QFileInfo entry(path);
    if (!path.startsWith('/') || path.startsWith("//") || !entry.isFile() || !entry.isReadable())
        return {};
    const auto resolved = entry.canonicalFilePath();
    if (resolved.isEmpty())
        return {};
    const QStorageInfo volume(resolved);
    static const QSet<QByteArray> local_types{"ext2",  "ext3", "ext4", "btrfs", "xfs",     "zfs",  "f2fs",
                                              "ntfs3", "ntfs", "vfat", "exfat", "overlay", "tmpfs"};
    if (!volume.isValid() || !volume.isReady() || !local_types.contains(volume.fileSystemType().toLower()))
        return {};
    try {
        return Application::resolve_application(path).executable_path;
    } catch (const std::invalid_argument &) {
        // A missing Exec target or invalid local entry does not invalidate a portable card.
        return {};
    } catch (const std::runtime_error &) {
        // The entry can disappear between review and import.
        return {};
    }
}
}
#endif

void Manager::apply_catalog_preview(const QVector<app_record> &applications, QVector<discovery_issue> issues,
                                    const std::shared_ptr<discovery_control> &cancelled,
                                    const import_conflict_policy policy,
                                    const std::function<void(qsizetype, qsizetype)> &report_progress, const bool quiet,
                                    const std::optional<inventory_choices> &inventory) {
    catalog_import_result count;
    try {
        auto changes = inventory ? prepare_discovery_changes(*inventory, *cancelled) : discovery_changes{};
        auto selected = applications;
#ifdef Q_OS_LINUX
        if (!inventory) {
            // Read only approved JSON targets, before opening the write transaction. File picks already have a source.
            QHash<QString, QString> executables;
            for (qsizetype index = 0; index < applications.size(); ++index) {
                if (cancelled && cancelled->phase.load() == discovery_phase::cancelling)
                    throw DiscoveryCancelled();
                const auto &record = applications.at(index);
                if (!record.executable_path.isEmpty() || !record.discovery_source.isEmpty() ||
                    !record.discovery_sources.isEmpty() || Application::target_kind(record) != "desktop")
                    continue;
                if (!executables.contains(record.path))
                    executables.insert(record.path, local_desktop_executable(record.path));
                const auto executable = executables.value(record.path);
                if (!executable.isEmpty()) {
                    selected[index].executable_path = executable;
                    selected[index].discovery_source = record.path;
                }
            }
        }
#endif
        count = this->store->import_records(selected, cancelled.get(), report_progress, &issues, policy,
                                            inventory ? &changes : nullptr);
    } catch (const DiscoveryCancelled &) {
        const auto message =
            inventory ? QCoreApplication::translate("Fora.Deck", "Scan cancelled; changes were not saved.")
                      : QCoreApplication::translate("Fora.Deck", "Import cancelled; changes were not saved.");
        emit this->discovery_report_ready(discovery_details(message, issues));
        if (!quiet)
            emit this->notification(message);
        throw;
    } catch (const std::exception &error) {
        issues.append({"SQLite", QString::fromUtf8(error.what())});
        const auto message = inventory
                                 ? QCoreApplication::translate("Fora.Deck", "Scan failed; changes were not saved.")
                                 : QCoreApplication::translate("Fora.Deck", "Import failed; changes were not saved.");
        emit this->discovery_report_ready(discovery_details(message, issues));
        throw;
    }
    auto status = inventory
                      ? QCoreApplication::translate("Fora.Deck", "Scan complete. Removed: %1.").arg(count.removed)
                      : QCoreApplication::translate("Fora.Deck", "Import complete. Updated: %1.").arg(count.updated);
    if (inventory && count.updated)
        status += " " + QCoreApplication::translate("Fora.Deck", "Application paths recovered: %1.").arg(count.updated);
    const auto message = discovery_summary(count.added, issues, status);
    emit this->discovery_report_ready(discovery_details(message, issues));
    if (count.removed) {
        emit discovery_dismissed({});
        emit undo_changed(store->can_undo_removal(), cancelled && cancelled->background);
    }
    if (inventory) {
        if (cancelled && cancelled->background)
            emit background_discovery_applied(count.updated, count.removed);
        else if (!quiet || count.added || count.removed || count.updated)
            emit notification(message);
    } else if (!quiet) {
        emit notification(
            QCoreApplication::translate("Fora.Deck", "Import complete. Added: %1. Already in the library: %2.")
                .arg(count.added)
                .arg(count.duplicates + count.updated));
    }
    this->refresh();
    if (inventory && !count.added_ids.isEmpty())
        emit applications_discovered(count.added_ids);
}

void Manager::backup_profile(const QString &path, const QString &database_path, const QString &settings_path,
                             const bool settings_ok) {
    if (!settings_ok)
        throw std::runtime_error(
            QCoreApplication::translate("Fora.Deck", "Could not save settings before creating a backup.")
                .toStdString());
    ProfileBackup::create(path, database_path, settings_path);
    emit this->notification(QCoreApplication::translate("Fora.Deck", "Full profile backup saved: %1").arg(path));
}

void Manager::restore_profile(const QString &path, const QString &database_path, const QString &settings_path,
                              const QByteArray &fingerprint, const bool settings_ok, const quint64 library_id,
                              const bool old_autostart) {
    if (this->monitor)
        this->monitor->stop();
    // Undo belongs to this connection, even if recovery later reopens the original profile.
    if (store && store->can_undo_removal()) {
        emit discovery_dismissed({});
        emit undo_changed(false);
    }
    this->store.reset();
    try {
        if (!settings_ok)
            throw std::runtime_error(
                QCoreApplication::translate("Fora.Deck", "Could not save settings before restoring the profile.")
                    .toStdString());
        const auto recovery = ProfileBackup::restore(path, database_path, settings_path, fingerprint);
        emit this->profile_replaced(recovery, old_autostart);
        this->initialize(library_id);
        if (!this->store)
            throw std::runtime_error(
                QCoreApplication::translate("Fora.Deck",
                                            "The profile was restored but could not be opened. Restart Fora.Deck.")
                    .toStdString());
    } catch (...) {
        const auto failure = std::current_exception();
        // Recovery can retain a committed replacement. Reopen whichever profile it selected.
        try {
            ProfileBackup::recover(database_path, settings_path);
            this->initialize(library_id);
        } catch (const std::exception &recovery_error) {
            emit this->result({library_id, "library", operation_state::error,
                               exception_error("library", recovery_error, operation_error_source::filesystem)});
        }
        std::rethrow_exception(failure);
    }
}

void Manager::export_diagnostics(const QString &path, const QByteArray &report, const QString &settings_path) {
    ProfileBackup::validate_output_path(path, store ? store->path() : database_path, settings_path);
    QSaveFile output(path);
    if (!output.open(QIODevice::WriteOnly) || output.write(report) != report.size() || !output.commit())
        throw std::runtime_error(
            QCoreApplication::translate("Fora.Deck", "Could not save the diagnostic report.").toStdString());
    emit this->notification(QCoreApplication::translate("Fora.Deck", "Diagnostic report saved."));
}
