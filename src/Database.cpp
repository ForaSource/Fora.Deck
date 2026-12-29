#include <algorithm>
#include <limits>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QTemporaryDir>
#include <stdexcept>
#include <string>

#include "Application.h"
#include "Database.h"
#include "FileQuery.h"
#include "LaunchIdentity.h"
#include "PathHelpers.h"
#include "ProfileSchema.h"
#include "SearchQuery.h"
#include "SqliteHelpers.h"

void Database::execute(const char *const sql) const {
    if (sqlite3_exec(get_connection(), sql, nullptr, nullptr, nullptr) != SQLITE_OK)
        throw std::runtime_error(std::string("Database initialization failed: ") + sqlite3_errmsg(get_connection()));
}

void Database::initialize() const {
    this->execute("PRAGMA foreign_keys = ON;");
    foradeck::migrate_profile(this->connection.get(), this->file_path);
}

Database::Database(const QString &database_path) : file_path(filesystem_path(database_path)) {
    if (file_path.empty())
        file_path = get_database_path();
    if (!this->file_path.is_absolute())
        throw std::invalid_argument("Database path must be absolute");
    std::filesystem::create_directories(this->file_path.parent_path());

    const auto utf8_path = this->file_path.u8string();
    const std::string path_string(utf8_path.begin(), utf8_path.end());
    sqlite3 *database_connection = nullptr;
    const int result =
        sqlite3_open_v2(path_string.c_str(), &database_connection, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr);
    this->connection.reset(database_connection);

    if (result != SQLITE_OK) {
        const auto *error_message =
            database_connection != nullptr ? sqlite3_errmsg(database_connection) : sqlite3_errstr(result);
        throw std::runtime_error(std::string("Cannot open database: ") + error_message);
    }

    sqlite3_busy_timeout(this->connection.get(), 1500);
    this->initialize();
    foradeck::validate_profile(get_connection());
    foradeck::prune_unused_launch_data(get_connection());
}

void Database::validate_application(const app_record &record) {
    if (record.name.trimmed().isEmpty() || record.name.size() > 256 || record.name.contains(QChar::Null) ||
        record.path.contains(QChar::Null) || record.arguments.contains(QChar::Null) ||
        record.working_directory.contains(QChar::Null)) {
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck", "Invalid application name or path.").toStdString());
    }
    Application::validate_launch_target(record);
    if (!Application::valid_launch_profile_id(record.default_launch_profile))
        throw std::invalid_argument("Invalid default launch profile");
    if (!record.working_directory.isEmpty() && !QFileInfo(record.working_directory).isAbsolute()) {
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck", "The working directory must be an absolute path.").toStdString());
    }
    if (record.path.size() > catalog_limits::text_length || record.arguments.size() > catalog_limits::text_length ||
        record.working_directory.size() > catalog_limits::text_length ||
        record.installation_directory.size() > catalog_limits::text_length ||
        record.icon_path.size() > catalog_limits::text_length || record.installation_directory.contains(QChar::Null) ||
        record.icon_path.contains(QChar::Null) || record.tags.size() > catalog_limits::tags_per_application) {
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck", "Paths and arguments: up to 32768 characters; tags: up to 256.")
                .toStdString());
    }
    if (record.aliases.size() > 32)
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck",
                                        "Use up to 32 aliases, each on one line with up to 256 characters.")
                .toStdString());
    for (const auto &alias : record.aliases)
        if (alias.trimmed().isEmpty() || alias.size() > 256 || alias.contains(QChar::Null) || alias.contains('\n') ||
            alias.contains('\r'))
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck",
                                            "Use up to 32 aliases, each on one line with up to 256 characters.")
                    .toStdString());
    for (const auto &tag : record.tags) {
        if (!valid_tag_name(tag))
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck", "Tag: up to 64 characters, without spaces, commas, or #.")
                    .toStdString());
    }
}

namespace {

void copy_discovery_sources(sqlite3 *connection, const qint64 from, const qint64 to) {
    foradeck::SqliteStatement sources(connection,
                                      "INSERT OR IGNORE INTO discovery_source(configuration_id,kind,source_key) "
                                      "SELECT ?,kind,source_key FROM discovery_source WHERE configuration_id=?;");
    sources.bind(1, to);
    sources.bind(2, from);
    sources.next();
}

class Transaction {
    sqlite3 *connection;
    bool committed = false;
    std::function<void()> before_commit;
    bool *commit_result = nullptr;

public:
    explicit Transaction(sqlite3 *const connection) : connection(connection) {
        if (sqlite3_exec(connection, "SAVEPOINT desktop_write;", nullptr, nullptr, nullptr) != SQLITE_OK) {
            throw std::runtime_error(sqlite3_errmsg(connection));
        }
    }
    Transaction(const Database &store, const catalog_write_check &check) : Transaction(store.get_connection()) {
        if (check.validate)
            check.validate(store.read(false));
        before_commit = check.before_commit;
        commit_result = check.committed;
    }
    ~Transaction() {
        if (!committed) {
            sqlite3_exec(connection, "ROLLBACK TO desktop_write; RELEASE desktop_write;", nullptr, nullptr, nullptr);
        }
    }
    void commit() {
        if (before_commit)
            before_commit();
        if (sqlite3_exec(connection, "RELEASE desktop_write;", nullptr, nullptr, nullptr) != SQLITE_OK) {
            throw std::runtime_error(sqlite3_errmsg(connection));
        }
        committed = true;
        if (commit_result)
            *commit_result = true;
    }
};

QSet<qint64> application_shortcut_ids(const catalog_snapshot &snapshot) {
    QSet<qint64> shortcuts;
    for (const auto &shortcut : snapshot.target_shortcuts)
        if (!shortcut.scenario)
            shortcuts.insert(shortcut.target_id);
    return shortcuts;
}
}

int Database::schema_version() const {
    return foradeck::read_schema_version(get_connection());
}

bool Database::is_first_run() const {
    foradeck::SqliteStatement state(get_connection(), "SELECT first_run FROM profile_state WHERE id=1;");
    return state.next() && state.number(0) != 0;
}

void Database::complete_first_run() {
    foradeck::sqlite_execute(get_connection(), "UPDATE profile_state SET first_run=0 WHERE id=1;");
}

void Database::backup_database(const QString &destination) const {
    foradeck::backup_database(get_connection(), filesystem_path(destination));
}

QString Database::restore_backup(const QString &source, const QString &destination) {
    const auto fail = [](const QString &message) { throw std::runtime_error(message.toStdString()); };
    if (!QFileInfo(source).isFile() ||
        QFileInfo(source).canonicalFilePath() == QFileInfo(destination).canonicalFilePath())
        fail(QCoreApplication::translate("Fora.Deck", "Select a different, existing SQLite backup file."));
    const auto parent = QFileInfo(destination).absolutePath();
    if (!QDir().mkpath(parent))
        fail(QCoreApplication::translate("Fora.Deck", "Could not create the library folder."));
    QTemporaryDir staging(parent + "/.foradeck-recovery-XXXXXX");
    if (!staging.isValid())
        fail(QCoreApplication::translate("Fora.Deck", "Could not create a recovery folder."));
    const auto restored = staging.filePath("restored.db");
    {
        sqlite3 *raw_source = nullptr;
        const auto opened = sqlite3_open_v2(source.toUtf8().constData(), &raw_source, SQLITE_OPEN_READONLY, nullptr);
        const std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)> input(raw_source, &sqlite3_close_v2);
        if (opened != SQLITE_OK)
            fail(QCoreApplication::translate("Fora.Deck", "Could not open the SQLite backup."));
        foradeck::SqliteStatement check(input.get(), "PRAGMA quick_check;");
        if (!check.next() || check.qtext(0) != "ok")
            fail(QCoreApplication::translate("Fora.Deck", "The SQLite backup is damaged."));
        foradeck::SqliteStatement schema(input.get(), "SELECT a.id,a.name,t.id,t.name,at.application_id,at.tag_id "
                                                      "FROM applications a, tags t, application_tags at LIMIT 0;");
        schema.next();
        sqlite3 *raw_destination = nullptr;
        const auto created = sqlite3_open(restored.toUtf8().constData(), &raw_destination);
        const std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)> output(raw_destination, &sqlite3_close_v2);
        if (created != SQLITE_OK)
            fail(QCoreApplication::translate("Fora.Deck", "Could not prepare the restored library."));
        auto *backup = sqlite3_backup_init(output.get(), "main", input.get(), "main");
        if (!backup)
            fail(QCoreApplication::translate("Fora.Deck", "Could not read the SQLite backup."));
        const auto copied = sqlite3_backup_step(backup, -1);
        const auto finished = sqlite3_backup_finish(backup);
        if (copied != SQLITE_DONE || finished != SQLITE_OK)
            fail(QCoreApplication::translate("Fora.Deck", "Could not copy the SQLite backup."));
        // Check the actual snapshot before migration or replacement, including pre-rename profile archives.
        foradeck::SqliteStatement reserved(output.get(), R"(
            SELECT 1 FROM sqlite_master WHERE lower(name) IN (
                '_foradeck_profile_manifest','_foradeck_profile_counts','_foradeck_profile_settings',
                '_xlibrary_profile_manifest','_xlibrary_profile_counts','_xlibrary_profile_settings');
        )");
        if (reserved.next())
            fail(QCoreApplication::translate("Fora.Deck",
                                             "This is a full profile backup. Use profile restore instead."));
    }
    // Проверяем схему и миграцию в отдельном файле, прежде чем трогать исходную БД.
    {
        Database candidate(restored);
        candidate.read();
    }
    QVector<QPair<QString, QString>> moved;
    for (const auto &suffix : {QString{}, QString("-wal"), QString("-shm"), QString("-journal")}) {
        const auto original = destination + suffix;
        if (!QFileInfo::exists(original))
            continue;
        const auto saved = staging.filePath("previous.db" + suffix);
        if (!QFile::rename(original, saved)) {
            for (auto it = moved.crbegin(); it != moved.crend(); ++it)
                QFile::rename(it->second, it->first);
            // При сбое отката сохраняем папку с исходными файлами для ручного восстановления.
            staging.setAutoRemove(false);
            fail(QCoreApplication::translate("Fora.Deck", "Could not preserve the current library. Recovery files: %1")
                     .arg(staging.path()));
        }
        moved.append({original, saved});
    }
    if (!QFile::rename(restored, destination)) {
        for (auto it = moved.crbegin(); it != moved.crend(); ++it)
            QFile::rename(it->second, it->first);
        staging.setAutoRemove(false);
        fail(QCoreApplication::translate("Fora.Deck", "Could not install the restored library. Recovery files: %1")
                 .arg(staging.path()));
    }
    if (!moved.isEmpty()) {
        staging.setAutoRemove(false);
        return staging.path();
    }
    return {};
}

catalog_snapshot Database::read(const bool check_availability) const {
    catalog_snapshot result;
    auto *connection = get_connection();
    foradeck::SqliteStatement applications(connection, R"(
        SELECT a.id, a.name, c.path, c.arguments, c.working_directory,
               coalesce(d.favorite,0), coalesce(d.last_launch,0),c.id,c.target_id,t.kind,c.installation_directory,c.icon_path,coalesce(d.default_launch_profile,''),c.executable_path,coalesce(d.launch_count,0)
        FROM applications a JOIN launch_configuration c ON c.id=a.configuration_id
        JOIN launch_target t ON t.id=c.target_id
        LEFT JOIN desktop_application d ON a.id = d.application_id ORDER BY a.id;
    )");
    QHash<qint64, qsizetype> rows;
    while (applications.next()) {
        app_record record;
        record.id = applications.number(0);
        record.name = applications.qtext(1);
        record.path = QDir::fromNativeSeparators(applications.qtext(2));
        record.arguments = applications.qtext(3);
        record.working_directory = applications.qtext(4);
        record.favorite = applications.number(5) != 0;
        record.last_launch = applications.number(6);
        record.configuration_id = applications.number(7);
        record.target_id = applications.number(8);
        record.target_kind = applications.qtext(9);
        record.installation_directory = applications.qtext(10);
        record.icon_path = applications.qtext(11);
        record.default_launch_profile = applications.qtext(12);
        record.executable_path = applications.qtext(13);
        record.launch_count = applications.number(14);
        if (check_availability)
            record.available = Application::target_available(record);
        rows.insert(record.id, result.applications.size());
        result.applications.append(std::move(record));
    }
    foradeck::SqliteStatement aliases(
        connection, "SELECT application_id,name FROM application_alias ORDER BY application_id,position;");
    while (aliases.next()) {
        const auto row = rows.constFind(aliases.number(0));
        if (row != rows.cend())
            result.applications[*row].aliases.append(aliases.qtext(1));
    }
    foradeck::SqliteStatement filters(
        connection,
        "SELECT f.id,f.name,f.query,f.section,f.tag,f.sort_mode,f.sort_order,c.options "
        "FROM saved_filter f LEFT JOIN file_collection c ON c.filter_id=f.id ORDER BY f.name COLLATE NOCASE,f.id;");
    while (filters.next()) {
        saved_filter record{filters.number(0),
                            filters.qtext(1),
                            filters.qtext(2),
                            filters.qtext(3),
                            filters.qtext(4),
                            static_cast<int>(filters.number(5)),
                            static_cast<Qt::SortOrder>(filters.number(6))};
        if (const auto options = filters.qtext(7); !options.isEmpty())
            record.collection = file_collection::parse(options);
        result.filters.append(std::move(record));
    }
    foradeck::SqliteStatement sources(connection,
                                      "SELECT a.id,s.source_key FROM applications a JOIN discovery_source s "
                                      "ON s.configuration_id=a.configuration_id ORDER BY s.kind,s.source_key;");
    while (sources.next()) {
        const auto row = rows.constFind(sources.number(0));
        if (row != rows.cend()) {
            auto &record = result.applications[*row];
            record.discovery_sources.append(sources.qtext(1));
            const auto &source = record.discovery_sources.constLast();
            // A relocated desktop entry may sort after the obsolete source retained for discovery.
            if (record.discovery_source.isEmpty() || (record.target_kind == "desktop" && source == record.path))
                record.discovery_source = source;
        }
    }
    for (auto &record : result.applications)
        if (record.target_kind == "steam" && record.discovery_sources.size() > 1)
            record.discovery_source = Application::current_steam_manifest(record);
    foradeck::SqliteStatement tags(connection, "SELECT name FROM tags ORDER BY name COLLATE NOCASE;");
    while (tags.next()) {
        result.tags.append(tags.qtext(0));
    }
    foradeck::SqliteStatement links(
        connection,
        "SELECT at.application_id, t.name FROM application_tags at JOIN tags t ON t.id = at.tag_id ORDER BY t.name;");
    while (links.next()) {
        const auto row = rows.constFind(links.number(0));
        if (row != rows.cend()) {
            result.applications[*row].tags.append(links.qtext(1));
        }
    }
    result.workspaces = foradeck::read_workspaces(connection);
    foradeck::SqliteStatement scenarios(connection, "SELECT id, name FROM desktop_scenario ORDER BY name;");
    while (scenarios.next()) {
        scenario_record record{scenarios.number(0), scenarios.qtext(1), {}};
        foradeck::SqliteStatement steps(
            connection, "SELECT application_id, delay_ms, enabled, launch_profile FROM desktop_scenario_step WHERE "
                        "scenario_id = ? ORDER BY position;");
        steps.bind(1, record.id);
        while (steps.next()) {
            record.steps.append(
                {steps.number(0), static_cast<int>(steps.number(1)), steps.number(2) != 0, steps.qtext(3)});
        }
        result.scenarios.append(std::move(record));
    }
    foradeck::SqliteStatement shortcuts(
        connection,
        "SELECT scenario_id IS NOT NULL,coalesce(application_id,scenario_id),sequence FROM target_shortcut;");
    while (shortcuts.next())
        result.target_shortcuts.append({shortcuts.number(0) != 0, shortcuts.number(1), shortcuts.qtext(2)});
    foradeck::SqliteStatement usage(connection, "SELECT path,use_count,last_used FROM file_usage;");
    while (usage.next())
        result.file_usage.insert(usage.qtext(0), {usage.number(1), usage.number(2)});
    return result;
}

void Database::save_target_shortcut(const bool scenario, const qint64 id, const QString &sequence) {
    if (id <= 0 || sequence.size() > 128 || sequence.contains(QChar::Null))
        throw std::invalid_argument("Invalid target shortcut");
    auto *connection = get_connection();
    foradeck::SqliteStatement target(connection, scenario ? "SELECT id FROM desktop_scenario WHERE id=?;"
                                                          : "SELECT id FROM applications WHERE id=?;");
    target.bind(1, id);
    if (!target.next())
        throw std::invalid_argument("The shortcut target no longer exists");
    const auto column = scenario ? "scenario_id" : "application_id";
    if (sequence.isEmpty()) {
        const auto sql = std::string("DELETE FROM target_shortcut WHERE ") + column + "=?;";
        foradeck::SqliteStatement remove(connection, sql.c_str());
        remove.bind(1, id);
        remove.next();
    } else {
        const auto sql = std::string("INSERT INTO target_shortcut(") + column +
                         ",sequence) VALUES(?,?) "
                         "ON CONFLICT(" +
                         column + ") DO UPDATE SET sequence=excluded.sequence;";
        foradeck::SqliteStatement save(connection, sql.c_str());
        save.bind(1, id);
        save.bind(2, sequence);
        save.next();
    }
}

struct Database::tag_dictionary {
    QHash<QString, QString> canonical;
    QSet<QString> exact;
    bool loaded = false;

    void load(sqlite3 *const connection) {
        if (loaded)
            return;
        foradeck::SqliteStatement existing(connection, "SELECT name FROM tags;");
        while (existing.next()) {
            const auto name = existing.qtext(0);
            canonical.insert(tag_name_key(name), name);
            exact.insert(name);
        }
        loaded = true;
    }
};

void Database::write_metadata(const qint64 id, const app_record &record, tag_dictionary *const tags) {
    auto *connection = get_connection();
    foradeck::SqliteStatement metadata(connection, R"(
        INSERT INTO desktop_application(application_id, favorite, default_launch_profile) VALUES(?,?,?)
        ON CONFLICT(application_id) DO UPDATE SET favorite=excluded.favorite,default_launch_profile=excluded.default_launch_profile;
    )");
    metadata.bind(1, id);
    metadata.bind(2, record.favorite);
    metadata.bind(3, record.default_launch_profile);
    metadata.next();
    foradeck::SqliteStatement clear_aliases(connection, "DELETE FROM application_alias WHERE application_id=?;");
    clear_aliases.bind(1, id);
    clear_aliases.next();
    QSet<QString> alias_keys;
    qint64 alias_position = 0;
    for (const auto &name : record.aliases) {
        const auto key = name.trimmed().normalized(QString::NormalizationForm_C).toCaseFolded();
        if (alias_keys.contains(key))
            continue;
        alias_keys.insert(key);
        foradeck::SqliteStatement alias(connection,
                                        "INSERT INTO application_alias(application_id,position,name) VALUES(?,?,?);");
        alias.bind(1, id);
        alias.bind(2, alias_position++);
        alias.bind(3, name.trimmed());
        alias.next();
    }
    foradeck::SqliteStatement clear(connection, "DELETE FROM application_tags WHERE application_id = ?;");
    clear.bind(1, id);
    clear.next();
    if (record.tags.isEmpty())
        return;
    tag_dictionary local;
    auto &dictionary = tags ? *tags : local;
    dictionary.load(connection);
    for (const auto &tag : record.tags) {
        const auto key = tag_name_key(tag);
        // Preserve exact assignments in older profiles that already contain equivalent spellings.
        const auto canonical_tag = dictionary.exact.contains(tag) ? tag : dictionary.canonical.value(key, tag);
        if (!dictionary.exact.contains(canonical_tag)) {
            foradeck::SqliteStatement create(connection, "INSERT INTO tags(name) VALUES(?);");
            create.bind(1, canonical_tag);
            create.next();
            dictionary.canonical.insert(key, canonical_tag);
            dictionary.exact.insert(canonical_tag);
        }
        foradeck::SqliteStatement link(connection,
                                       "INSERT OR IGNORE INTO application_tags SELECT ?, id FROM tags WHERE name = ?;");
        link.bind(1, id);
        link.bind(2, canonical_tag);
        link.next();
    }
}

void Database::write_launch_location(const qint64 configuration_id, const QString &directory, const QString &icon,
                                     const QString &executable) {
    foradeck::SqliteStatement update(
        get_connection(),
        "UPDATE launch_configuration SET installation_directory=?,icon_path=?,executable_path=? WHERE id=?;");
    update.bind(1, directory);
    update.bind(2, icon);
    update.bind(3, executable);
    update.bind(4, configuration_id);
    update.next();
}

void Database::merge_launch_location(const qint64 configuration_id, const app_record &record) {
    foradeck::SqliteStatement location(get_connection(), R"(
        UPDATE launch_configuration SET installation_directory=coalesce(nullif(installation_directory,''),?),
                                        executable_path=coalesce(nullif(executable_path,''),?),
                                        icon_path=coalesce(nullif(icon_path,''),?) WHERE id=?;
    )");
    location.bind(1, record.installation_directory);
    location.bind(2, record.executable_path);
    location.bind(3, record.icon_path);
    location.bind(4, configuration_id);
    location.next();
}

void Database::write_source(const qint64 configuration_id, const app_record &record) {
    auto sources = record.discovery_sources;
    if (!record.discovery_source.isEmpty())
        sources.append(record.discovery_source);
    sources.removeDuplicates();
    for (const auto &path : sources) {
        if (path.isEmpty())
            continue;
        foradeck::SqliteStatement source(
            get_connection(),
            "INSERT OR IGNORE INTO discovery_source(configuration_id,kind,source_key) VALUES(?,?,?);");
        source.bind(1, configuration_id);
        source.bind(2, !Application::file_target(record) ? Application::target_kind(record)
                       : QFileInfo(path).suffix().compare("desktop", Qt::CaseInsensitive) == 0 ? QString("desktop")
                       : QFileInfo(path).suffix().compare("lnk", Qt::CaseInsensitive) == 0     ? QString("shortcut")
                                                                                               : QString("discovery"));
        source.bind(3, path);
        source.next();
    }
}

qint64 Database::save_application(const app_record &record, const catalog_write_check &check) {
    validate_application(record);
    auto *connection = get_connection();
    Transaction transaction(*this, check);
    qint64 configuration_id = 0;
    qint64 previous_configuration_id = 0;
    bool same_target = false;
    if (record.id != 0) {
        foradeck::SqliteStatement current(
            connection, "SELECT c.id,c.path,c.arguments,c.working_directory,t.kind FROM applications a "
                        "JOIN launch_configuration c ON c.id=a.configuration_id "
                        "JOIN launch_target t ON t.id=c.target_id WHERE a.id=?;");
        current.bind(1, record.id);
        if (current.next()) {
            previous_configuration_id = current.number(0);
            same_target = current.qtext(4) == Application::target_kind(record) &&
                          normalized_path(current.qtext(1)) == normalized_path(record.path);
            if (same_target && launch_configuration_key(current.qtext(1), current.qtext(2), current.qtext(3)) ==
                                   launch_configuration_key(record.path, record.arguments, record.working_directory))
                configuration_id = previous_configuration_id;
        }
    }
    if (configuration_id == 0) {
        configuration_id = foradeck::ensure_launch_configuration(connection, record);
        foradeck::SqliteStatement duplicate(connection,
                                            "SELECT id FROM applications WHERE configuration_id=? AND id<>? LIMIT 1;");
        duplicate.bind(1, configuration_id);
        duplicate.bind(2, record.id);
        if (duplicate.next())
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck", "This launch configuration is already in the library.")
                    .toStdString());
    }
    write_launch_location(configuration_id, record.installation_directory, record.icon_path, record.executable_path);
    qint64 id = record.id;
    if (id == 0) {
        foradeck::SqliteStatement insert(connection, "INSERT INTO applications(name,configuration_id) VALUES(?,?);");
        insert.bind(1, record.name);
        insert.bind(2, configuration_id);
        insert.next();
        id = sqlite3_last_insert_rowid(connection);
    } else {
        foradeck::SqliteStatement update(connection, "UPDATE applications SET name=?,configuration_id=? WHERE id=?;");
        update.bind(1, record.name);
        update.bind(2, configuration_id);
        update.bind(3, id);
        update.next();
        if (sqlite3_changes(connection) == 0)
            throw std::runtime_error(
                QCoreApplication::translate("Fora.Deck", "The application has already been removed from the library.")
                    .toStdString());
    }
    if (record.id == 0 || Application::target_kind(record) == "desktop" || Application::target_kind(record) == "steam")
        write_source(configuration_id, record);
    write_metadata(id, record);
    if (previous_configuration_id && previous_configuration_id != configuration_id) {
        // An arguments-only edit must retain the sources even when the editor omitted discovery metadata.
        if (same_target)
            copy_discovery_sources(connection, previous_configuration_id, configuration_id);
        foradeck::prune_unused_launch_data(connection);
    }
    transaction.commit();
    return id;
}

void Database::remove_application(const qint64 id) {
    remove_applications({id});
}

void Database::remove_applications(const QVector<qint64> &ids, const catalog_write_check &check) {
    if (ids.isEmpty())
        return;
    Transaction transaction(*this, check);
    auto backup = delete_applications(ids);
    transaction.commit();
    last_removal = std::move(backup);
}

Database::removal_snapshot Database::delete_applications(const QVector<qint64> &ids) {
    const QSet<qint64> selected(ids.cbegin(), ids.cend());
    auto *connection = get_connection();
    if (can_undo_removal())
        foradeck::prune_unused_launch_data(connection);
    auto backup = read();
    QHash<qint64, qint64> configurations;
    for (const auto &record : backup.applications)
        configurations.insert(record.id, record.configuration_id);
    backup.applications.erase(std::remove_if(backup.applications.begin(), backup.applications.end(),
                                             [&](const app_record &record) { return !selected.contains(record.id); }),
                              backup.applications.end());
    if (backup.applications.size() != selected.size())
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck", "The selection changed. Select applications again.")
                .toStdString());
    backup.scenarios.erase(std::remove_if(backup.scenarios.begin(), backup.scenarios.end(),
                                          [&](const scenario_record &record) {
                                              return std::none_of(record.steps.cbegin(), record.steps.cend(),
                                                                  [&](const scenario_step &step) {
                                                                      return selected.contains(step.application_id);
                                                                  });
                                          }),
                           backup.scenarios.end());
    for (auto &workspace : backup.workspaces)
        workspace.items.removeIf([&](const workspace_item &item) { return !selected.contains(item.application_id); });
    backup.workspaces.removeIf([](const workspace_record &workspace) { return workspace.items.isEmpty(); });
    for (const auto id : selected) {
        foradeck::SqliteStatement statement(connection, "DELETE FROM applications WHERE id=?;");
        statement.bind(1, id);
        statement.next();
    }
    return {std::move(backup), std::move(configurations)};
}

void Database::undo_removal(const catalog_write_check &check) {
    if (!can_undo_removal())
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck", "There is no application removal to undo.").toStdString());
    auto *connection = get_connection();
    Transaction transaction(*this, check);
    const auto current = read();
    QSet<qint64> deleted_ids;
    for (const auto &record : last_removal.catalog.applications)
        deleted_ids.insert(record.id);
    const auto fail = [] {
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck",
                                        "The library or a linked scenario changed. Undo would overwrite changes.")
                .toStdString());
    };
    for (const auto &before : last_removal.catalog.scenarios) {
        const auto now = std::find_if(current.scenarios.cbegin(), current.scenarios.cend(),
                                      [&](const scenario_record &record) { return record.id == before.id; });
        if (now == current.scenarios.cend())
            fail();
        qsizetype index = 0;
        for (const auto &step : before.steps) {
            if (deleted_ids.contains(step.application_id))
                continue;
            if (index >= now->steps.size())
                fail();
            const auto &other = now->steps[index++];
            if (step.application_id != other.application_id || step.delay_ms != other.delay_ms ||
                step.enabled != other.enabled || step.launch_profile != other.launch_profile)
                fail();
        }
        if (index != now->steps.size())
            fail();
    }
    tag_dictionary tags;
    for (const auto &record : last_removal.catalog.applications) {
        // A second connection can collect orphaned rows while this session still owns the undo snapshot.
        auto configuration_id = record.configuration_id;
        foradeck::SqliteStatement stored(connection, "SELECT path,arguments,working_directory "
                                                     "FROM launch_configuration WHERE id=?;");
        stored.bind(1, configuration_id);
        const auto recreate = !stored.next() || QDir::fromNativeSeparators(stored.qtext(0)) != record.path ||
                              stored.qtext(1) != record.arguments || stored.qtext(2) != record.working_directory;
        if (recreate)
            configuration_id = foradeck::ensure_launch_configuration(connection, record);
        foradeck::SqliteStatement conflict(connection, "SELECT id FROM applications WHERE id=? OR configuration_id=?;");
        conflict.bind(1, record.id);
        conflict.bind(2, configuration_id);
        while (conflict.next())
            if (conflict.number(0) == record.id ||
                last_removal.configurations.value(conflict.number(0)) != record.configuration_id)
                fail();
        if (recreate) {
            write_launch_location(configuration_id, record.installation_directory, record.icon_path,
                                  record.executable_path);
            write_source(configuration_id, record);
        }
        foradeck::SqliteStatement insert(connection,
                                         "INSERT INTO applications(id,name,configuration_id) VALUES(?,?,?);");
        insert.bind(1, record.id);
        insert.bind(2, record.name);
        insert.bind(3, configuration_id);
        insert.next();
        write_metadata(record.id, record, &tags);
        foradeck::SqliteStatement history(
            connection, "UPDATE desktop_application SET last_launch=?,launch_count=? WHERE application_id=?;");
        history.bind(1, record.last_launch);
        history.bind(2, record.launch_count);
        history.bind(3, record.id);
        history.next();
    }
    for (const auto &shortcut : last_removal.catalog.target_shortcuts)
        if (!shortcut.scenario && deleted_ids.contains(shortcut.target_id))
            save_target_shortcut(false, shortcut.target_id, shortcut.sequence);
    for (const auto &scenario : last_removal.catalog.scenarios) {
        foradeck::SqliteStatement clear(connection, "DELETE FROM desktop_scenario_step WHERE scenario_id=?;");
        clear.bind(1, scenario.id);
        clear.next();
        for (qsizetype index = 0; index < scenario.steps.size(); ++index) {
            const auto &step = scenario.steps[index];
            foradeck::SqliteStatement insert(connection, "INSERT INTO "
                                                         "desktop_scenario_step(scenario_id,position,application_id,"
                                                         "delay_ms,enabled,launch_profile) VALUES(?,?,?,?,?,?);");
            insert.bind(1, scenario.id);
            insert.bind(2, index);
            insert.bind(3, step.application_id);
            insert.bind(4, step.delay_ms);
            insert.bind(5, step.enabled);
            insert.bind(6, step.launch_profile);
            insert.next();
        }
    }
    for (const auto &workspace : last_removal.catalog.workspaces) {
        const auto existing = std::ranges::find(current.workspaces, workspace.id, &workspace_record::id);
        if (existing == current.workspaces.cend())
            continue;
        for (auto item : workspace.items) {
            const auto application_id = item.application_id;
            const auto resource = std::ranges::find(existing->items, item.id, &workspace_item::id);
            item.application_id = 0;
            if (resource == existing->items.cend() || *resource != item)
                continue;
            foradeck::SqliteStatement link(
                connection,
                "UPDATE workspace_item SET application_id=? WHERE workspace_id=? AND id=? AND application_id IS NULL;");
            link.bind(1, application_id);
            link.bind(2, workspace.id);
            link.bind(3, item.id);
            link.next();
        }
    }
    transaction.commit();
    last_removal = {};
}

void Database::update_metadata(const QVector<qint64> &ids, const QStringList &add_tags, const QStringList &remove_tags,
                               const int favorite, const catalog_write_check &check) {
    const QSet<qint64> selected(ids.cbegin(), ids.cend());
    if (selected.isEmpty())
        return;
    Transaction transaction(*this, check);
    const auto current = read();
    qsizetype updated_count = 0;
    for (auto record : current.applications) {
        if (!selected.contains(record.id))
            continue;
        for (const auto &tag : remove_tags)
            record.tags.removeIf([&](const QString &name) { return tag_name_key(name) == tag_name_key(tag); });
        for (const auto &tag : add_tags)
            if (!has_tag(record.tags, tag))
                record.tags.append(tag);
        if (favorite >= 0)
            record.favorite = favorite != 0;
        validate_application(record);
        write_metadata(record.id, record);
        ++updated_count;
    }
    if (updated_count != selected.size())
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck", "The selection changed. Select applications again.")
                .toStdString());
    transaction.commit();
}

void Database::save_filter(const saved_filter &record, const catalog_write_check &check) {
    if (record.id < 0 ||
        (record.collection && (record.section == "running" || !record.collection->accepts_query(record.query))) ||
        record.name.trimmed().isEmpty() || record.name.size() > 128 || record.name.contains(QChar::Null) ||
        record.query.size() > catalog_limits::text_length || record.query.contains(QChar::Null) ||
        (record.section != "library" && record.section != "favorites" && record.section != "running") ||
        (!record.tag.isEmpty() && !valid_tag_name(record.tag)) || record.sort_mode < 0 || record.sort_mode > 4 ||
        (record.sort_order != Qt::AscendingOrder && record.sort_order != Qt::DescendingOrder))
        throw std::invalid_argument(QCoreApplication::translate("Fora.Deck", "Invalid saved filter.").toStdString());
    Transaction transaction(*this, check);
    foradeck::SqliteStatement names(get_connection(), "SELECT id,name FROM saved_filter;");
    while (names.next())
        if (names.number(0) != record.id && names.qtext(1).toCaseFolded() == record.name.toCaseFolded())
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck", "A filter with this name already exists.").toStdString());
    foradeck::SqliteStatement write(
        get_connection(),
        record.id ? "UPDATE saved_filter SET name=?,query=?,section=?,tag=?,sort_mode=?,sort_order=? WHERE id=?;"
                  : "INSERT INTO saved_filter(name,query,section,tag,sort_mode,sort_order) VALUES(?,?,?,?,?,?);");
    write.bind(1, record.name);
    write.bind(2, record.query);
    write.bind(3, record.section);
    write.bind(4, record.tag);
    write.bind(5, record.sort_mode);
    write.bind(6, static_cast<int>(record.sort_order));
    if (record.id)
        write.bind(7, record.id);
    write.next();
    if (record.id && sqlite3_changes(get_connection()) != 1)
        throw std::invalid_argument(QCoreApplication::translate("Fora.Deck", "Invalid saved filter.").toStdString());
    const qint64 id = record.id ? record.id : sqlite3_last_insert_rowid(get_connection());
    if (record.collection) {
        foradeck::SqliteStatement rule(get_connection(),
                                       "INSERT INTO file_collection(filter_id,options) VALUES(?,?) "
                                       "ON CONFLICT(filter_id) DO UPDATE SET options=excluded.options;");
        rule.bind(1, id);
        rule.bind(2, record.collection->serialize());
        rule.next();
    } else if (record.id) {
        foradeck::SqliteStatement remove(get_connection(), "DELETE FROM file_collection WHERE filter_id=?;");
        remove.bind(1, id);
        remove.next();
    }
    transaction.commit();
}

void Database::remove_filter(const qint64 id, const catalog_write_check &check) {
    Transaction transaction(*this, check);
    foradeck::SqliteStatement remove(get_connection(), "DELETE FROM saved_filter WHERE id=?;");
    remove.bind(1, id);
    remove.next();
    transaction.commit();
}

void Database::update_filter_tags(const QString &old_name, const QString &new_name) {
    if (old_name.isEmpty())
        return;
    foradeck::SqliteStatement filters(get_connection(), "SELECT f.id,f.query,f.tag,c.options FROM saved_filter f "
                                                        "LEFT JOIN file_collection c ON c.filter_id=f.id;");
    while (filters.next()) {
        const auto options = filters.qtext(3);
        const auto advanced = !options.isEmpty() && file_collection::parse(options).expressions;
        const auto query = advanced ? search_query::rewrite_file_tag(filters.qtext(1), old_name, new_name)
                                    : search_query::rewrite_tag(filters.qtext(1), old_name, new_name);
        if (query.size() > catalog_limits::text_length)
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck", "Renaming this tag would make a saved filter query too long "
                                                         "(maximum 32768 characters).")
                    .toStdString());
        if (advanced && !file_collection{}.accepts_query(query))
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck", "Invalid saved filter.").toStdString());
        const auto tag = tag_name_key(filters.qtext(2)) == tag_name_key(old_name) ? new_name : filters.qtext(2);
        foradeck::SqliteStatement update(get_connection(), "UPDATE saved_filter SET query=?,tag=? WHERE id=?;");
        update.bind(1, query);
        update.bind(2, tag);
        update.bind(3, filters.number(0));
        update.next();
    }
}

void Database::save_tag(const QString &old_name, const QString &new_name, const catalog_write_check &check) {
    if (!valid_tag_name(new_name))
        throw std::invalid_argument(QCoreApplication::translate("Fora.Deck", "Invalid tag name.").toStdString());
    Transaction transaction(*this, check);
    foradeck::SqliteStatement existing(get_connection(), "SELECT name FROM tags;");
    while (existing.next()) {
        if (existing.qtext(0) != old_name && tag_name_key(existing.qtext(0)) == tag_name_key(new_name)) {
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck", "A tag with this name already exists.").toStdString());
        }
    }
    foradeck::SqliteStatement statement(get_connection(), old_name.isEmpty()
                                                              ? "INSERT INTO tags(name) VALUES(?);"
                                                              : "UPDATE tags SET name = ? WHERE name = ?;");
    statement.bind(1, new_name);
    if (!old_name.isEmpty()) {
        statement.bind(2, old_name);
    }
    statement.next();
    update_filter_tags(old_name, new_name);
    transaction.commit();
    // Undo restores tag names, so keep its snapshot in sync only after the rename has committed.
    if (!old_name.isEmpty()) {
        for (auto &record : last_removal.catalog.applications)
            if (const auto index = record.tags.indexOf(old_name); index >= 0)
                record.tags[index] = new_name;
    }
}

void Database::remove_tag(const QString &name, const catalog_write_check &check) {
    Transaction transaction(*this, check);
    foradeck::SqliteStatement statement(get_connection(), "DELETE FROM tags WHERE name = ?;");
    statement.bind(1, name);
    statement.next();
    update_filter_tags(name, {});
    transaction.commit();
    for (auto &record : last_removal.catalog.applications)
        record.tags.removeAll(name);
}

qint64 Database::save_scenario(const scenario_record &record, const catalog_write_check &check) {
    if (record.name.trimmed().isEmpty() || record.name.size() > 128 || record.steps.isEmpty() ||
        record.steps.size() > 1000) {
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck", "Enter a scenario name and between 1 and 1000 steps.")
                .toStdString());
    }
    auto *connection = get_connection();
    Transaction transaction(*this, check);
    auto id = record.id;
    if (id == 0) {
        foradeck::SqliteStatement insert(connection, "INSERT INTO desktop_scenario(name) VALUES(?);");
        insert.bind(1, record.name);
        insert.next();
        id = sqlite3_last_insert_rowid(connection);
    } else {
        foradeck::SqliteStatement update(connection, "UPDATE desktop_scenario SET name = ? WHERE id = ?;");
        update.bind(1, record.name);
        update.bind(2, id);
        update.next();
        foradeck::SqliteStatement clear(connection, "DELETE FROM desktop_scenario_step WHERE scenario_id = ?;");
        clear.bind(1, id);
        clear.next();
    }
    for (qsizetype index = 0; index < record.steps.size(); ++index) {
        const auto &step = record.steps[index];
        foradeck::SqliteStatement insert(
            connection,
            "INSERT INTO desktop_scenario_step(scenario_id,position,application_id,delay_ms,enabled,launch_profile) "
            "VALUES(?,?,?,?,?,?);");
        insert.bind(1, id);
        insert.bind(2, index);
        insert.bind(3, step.application_id);
        insert.bind(4, step.delay_ms);
        if (!Application::valid_launch_profile_id(step.launch_profile))
            throw std::invalid_argument("Invalid scenario launch profile");
        insert.bind(5, step.enabled);
        insert.bind(6, step.launch_profile);
        insert.next();
    }
    transaction.commit();
    return id;
}

void Database::remove_scenario(const qint64 id, const catalog_write_check &check) {
    Transaction transaction(*this, check);
    foradeck::SqliteStatement statement(get_connection(), "DELETE FROM desktop_scenario WHERE id = ?;");
    statement.bind(1, id);
    statement.next();
    transaction.commit();
}

qint64 Database::save_workspace(const workspace_record &record, const catalog_write_check &check) {
    if (const auto issue = foradeck::workspace_record_issue(record); !issue.isEmpty())
        throw std::invalid_argument(issue.toStdString());
    auto *connection = get_connection();
    Transaction transaction(*this, check);
    auto id = record.id;
    const auto name = record.name.trimmed();
    const auto key = foradeck::workspace_name_key(name);
    const auto now = QDateTime::currentSecsSinceEpoch();
    foradeck::SqliteStatement duplicate(connection, "SELECT 1 FROM workspace WHERE name_key=? AND id<>?;");
    duplicate.bind(1, key);
    duplicate.bind(2, id);
    if (duplicate.next())
        throw std::invalid_argument(
            QCoreApplication::translate("Workspaces", "This workspace name is already in use.").toStdString());
    if (id == 0) {
        foradeck::SqliteStatement insert(connection,
                                         "INSERT INTO workspace(name,name_key,created_at,updated_at) VALUES(?,?,?,?);");
        insert.bind(1, name);
        insert.bind(2, key);
        insert.bind(3, now);
        insert.bind(4, now);
        insert.next();
        id = sqlite3_last_insert_rowid(connection);
    } else {
        foradeck::SqliteStatement update(connection, "UPDATE workspace SET name=?,name_key=?,updated_at=? WHERE id=?;");
        update.bind(1, name);
        update.bind(2, key);
        update.bind(3, now);
        update.bind(4, id);
        update.next();
        if (sqlite3_changes(connection) != 1)
            throw std::invalid_argument(
                QCoreApplication::translate("Workspaces", "The workspace was removed.").toStdString());
    }

    QSet<qint64> old_items;
    {
        foradeck::SqliteStatement select(connection, "SELECT id FROM workspace_item WHERE workspace_id=?;");
        select.bind(1, id);
        while (select.next())
            old_items.insert(select.number(0));
    }
    for (const auto &item : record.items)
        if (item.id && !old_items.contains(item.id))
            throw std::invalid_argument(
                QCoreApplication::translate("Workspaces", "The resource list has changed.").toStdString());

    foradeck::SqliteStatement clear(connection, "DELETE FROM workspace_item WHERE workspace_id=?;");
    clear.bind(1, id);
    clear.next();
    for (qsizetype position = 0; position < record.items.size(); ++position) {
        const auto &item = record.items[position];
        QString display_name = item.display_name;
        if (item.application_id) {
            foradeck::SqliteStatement app(connection, "SELECT name FROM applications WHERE id=?;");
            app.bind(1, item.application_id);
            if (!app.next())
                throw std::invalid_argument(
                    QCoreApplication::translate("Workspaces", "The library application was removed.").toStdString());
            display_name = app.qtext(0).left(256);
            display_name.removeIf([](const QChar character) { return character.category() == QChar::Other_Control; });
        }
        if (item.browser_set && !item.display_name.isEmpty())
            display_name = item.display_name;
        foradeck::SqliteStatement insert(connection, R"(
            INSERT INTO workspace_item(id,workspace_id,position,kind,application_id,target,display_name,
                                       launch_profile,enabled,reuse_existing)
            VALUES(nullif(?,0),?,?,?,nullif(?,0),?,?,?,?,?);
        )");
        insert.bind(1, item.id);
        insert.bind(2, id);
        insert.bind(3, position);
        insert.bind(4, static_cast<qint64>(item.kind));
        insert.bind(5, item.application_id);
        insert.bind(6, item.target);
        insert.bind(7, display_name);
        insert.bind(8, item.launch_profile);
        insert.bind(9, item.enabled);
        insert.bind(10, item.reuse_existing);
        insert.next();
        const auto item_id = sqlite3_last_insert_rowid(connection);
        if (item.condition || item.requires_ready) {
            foradeck::SqliteStatement rule(connection, "INSERT INTO workspace_condition(item_id,rule) VALUES(?,?);");
            rule.bind(1, item_id);
            rule.bind(2, item.condition
                             ? QString::fromUtf8(QJsonDocument(foradeck::workspace_condition_json(*item.condition))
                                                     .toJson(QJsonDocument::Compact))
                             : QStringLiteral("requires_ready"));
            rule.next();
        }
        if (item.browser_set) {
            foradeck::SqliteStatement browser(connection, "INSERT INTO workspace_browser_set VALUES(?,?,?);");
            browser.bind(1, item_id);
            browser.bind(2, item.browser_set->private_window);
            const auto urls = QJsonArray::fromStringList(item.browser_set->urls);
            browser.bind(3, QString::fromUtf8(QJsonDocument(urls).toJson(QJsonDocument::Compact)));
            browser.next();
        }
        if (!item.placement)
            continue;
        const auto &placement = *item.placement;
        foradeck::SqliteStatement window(connection, "INSERT INTO workspace_window VALUES(?,?,?,?,?,?,?);");
        window.bind(1, item_id);
        window.bind(2, placement.monitor_id);
        window.bind_real(3, placement.geometry.x());
        window.bind_real(4, placement.geometry.y());
        window.bind_real(5, placement.geometry.width());
        window.bind_real(6, placement.geometry.height());
        window.bind(7, placement.maximized);
        window.next();
    }
    transaction.commit();
    return id;
}

void Database::remove_workspace(const qint64 id, const catalog_write_check &check) {
    Transaction transaction(*this, check);
    foradeck::SqliteStatement remove(get_connection(), "DELETE FROM workspace WHERE id=?;");
    remove.bind(1, id);
    remove.next();
    transaction.commit();
}

void Database::record_launch(const qint64 id) {
    foradeck::SqliteStatement statement(get_connection(),
                                        "INSERT INTO desktop_application(application_id,last_launch,launch_count) "
                                        "VALUES(?,?,1) ON CONFLICT(application_id) DO UPDATE SET "
                                        "last_launch=excluded.last_launch,"
                                        "launch_count=min(launch_count,9223372036854775806)+1;");
    statement.bind(1, id);
    statement.bind(2, QDateTime::currentSecsSinceEpoch());
    statement.next();
}

void Database::record_file_use(const QString &path) {
    if (!QFileInfo(path).isAbsolute() || path.contains(QChar::Null))
        throw std::invalid_argument("Invalid file history path");
    foradeck::SqliteStatement statement(get_connection(),
                                        "INSERT INTO file_usage(path,use_count,last_used) VALUES(?,1,?) "
                                        "ON CONFLICT(path) DO UPDATE SET "
                                        "use_count=min(use_count,9223372036854775806)+1,last_used=excluded.last_used;");
    statement.bind(1, normalized_path(path));
    statement.bind(2, QDateTime::currentSecsSinceEpoch());
    statement.next();
}

QString Database::path() const {
    return path_text(get_file_path());
}

void Database::clear_history() {
    Transaction transaction(get_connection());
    foradeck::sqlite_execute(get_connection(), "UPDATE desktop_application SET last_launch=0,launch_count=0; "
                                               "DELETE FROM file_usage;");
    transaction.commit();
    for (auto &record : last_removal.catalog.applications) {
        record.last_launch = 0;
        record.launch_count = 0;
    }
}

namespace {
std::optional<app_record> combined_application(const app_record &survivor, const app_record &duplicate,
                                               const QSet<qint64> &shortcuts) {
    if (survivor.default_launch_profile != duplicate.default_launch_profile ||
        (shortcuts.contains(survivor.id) && shortcuts.contains(duplicate.id)))
        return std::nullopt;

    auto combined = survivor;
    for (const auto &tag : duplicate.tags)
        if (!combined.tags.contains(tag))
            combined.tags.append(tag);
    QSet<QString> alias_keys{tag_name_key(combined.name.trimmed())};
    for (const auto &alias : combined.aliases)
        alias_keys.insert(tag_name_key(alias.trimmed()));
    const auto add_alias = [&](const QString &alias) {
        const auto key = tag_name_key(alias.trimmed());
        if (!alias_keys.contains(key)) {
            alias_keys.insert(key);
            combined.aliases.append(alias);
        }
    };
    const auto alternate_name = duplicate.name.trimmed();
    if (!alternate_name.isEmpty() && !alias_keys.contains(tag_name_key(alternate_name))) {
        if (alternate_name.size() > 256 || alternate_name.contains(QChar::Null) || alternate_name.contains('\n') ||
            alternate_name.contains('\r'))
            return std::nullopt;
        add_alias(alternate_name);
    }
    for (const auto &alias : duplicate.aliases)
        add_alias(alias);
    // Keep both cards when a lossless merge would exceed the catalog limits.
    if (combined.tags.size() > catalog_limits::tags_per_application || combined.aliases.size() > 32)
        return std::nullopt;

    combined.favorite |= duplicate.favorite;
    combined.last_launch = std::max(combined.last_launch, duplicate.last_launch);
    combined.launch_count =
        std::min(combined.launch_count, std::numeric_limits<qint64>::max() - duplicate.launch_count) +
        duplicate.launch_count;
    return combined;
}
}

bool Database::merge_duplicate_application(app_record &survivor, const app_record &duplicate, QSet<qint64> &shortcuts,
                                           tag_dictionary *const tags) {
    auto candidate = combined_application(survivor, duplicate, shortcuts);
    if (!candidate)
        return false;
    auto &combined = *candidate;
    write_metadata(combined.id, combined, tags);
    auto *connection = get_connection();
    foradeck::SqliteStatement history(
        connection, "UPDATE desktop_application SET last_launch=?,launch_count=? WHERE application_id=?;");
    history.bind(1, combined.last_launch);
    history.bind(2, combined.launch_count);
    history.bind(3, combined.id);
    history.next();
    if (combined.configuration_id != duplicate.configuration_id) {
        copy_discovery_sources(connection, duplicate.configuration_id, combined.configuration_id);
        merge_launch_location(combined.configuration_id, duplicate);
    }
    for (const auto *statement : {"UPDATE desktop_scenario_step SET application_id=? WHERE application_id=?;",
                                  "UPDATE workspace_item SET application_id=? WHERE application_id=?;",
                                  "UPDATE target_shortcut SET application_id=? WHERE application_id=?;"}) {
        foradeck::SqliteStatement reference(connection, statement);
        reference.bind(1, combined.id);
        reference.bind(2, duplicate.id);
        reference.next();
    }
    foradeck::SqliteStatement remove(connection, "DELETE FROM applications WHERE id=?;");
    remove.bind(1, duplicate.id);
    remove.next();
    if (shortcuts.remove(duplicate.id))
        shortcuts.insert(combined.id);
    survivor = std::move(combined);
    return true;
}

void Database::consolidate_duplicate_applications(catalog_snapshot snapshot) {
    auto shortcuts = application_shortcut_ids(snapshot);
    tag_dictionary tags;
    bool merged_any = false;
    QHash<QString, QVector<qsizetype>> survivors_by_launch;
    for (qsizetype index = 0; index < snapshot.applications.size(); ++index) {
        auto &card = snapshot.applications[index];
        auto &survivors = survivors_by_launch[Application::launch_key(card)];
        const bool merged = std::ranges::any_of(survivors, [&](const qsizetype survivor) {
            return merge_duplicate_application(snapshot.applications[survivor], card, shortcuts, &tags);
        });
        if (!merged)
            survivors.append(index);
        else
            merged_any = true;
    }
    if (merged_any)
        foradeck::prune_unused_launch_data(get_connection());
}

void Database::consolidate_duplicate_applications() {
    Transaction transaction(get_connection());
    consolidate_duplicate_applications(read());
    transaction.commit();
}

void Database::consolidate_discovered_application(const qint64 configuration_id, const app_record &record,
                                                  tag_dictionary *const tags) {
#ifdef Q_OS_WIN
    if (QFileInfo(record.discovery_source).suffix().compare("lnk", Qt::CaseInsensitive) != 0)
        return;
    foradeck::SqliteStatement count(get_connection(),
                                    "SELECT count(*) FROM applications a JOIN launch_configuration c "
                                    "ON c.id=a.configuration_id WHERE c.invocation_key=? AND c.arguments=?;");
    count.bind(1, foradeck::path_identity(filesystem_path(record.path), false));
    count.bind(2, record.arguments);
    if (!count.next() || count.number(0) < 2)
        return;
    const auto key = launch_configuration_key(record.path, record.arguments, record.working_directory);
    const auto name_key = record.name.normalized(QString::NormalizationForm_C).toCaseFolded();
    app_record merged;
    const auto snapshot = read();
    auto shortcuts = application_shortcut_ids(snapshot);
    for (const auto &existing : snapshot.applications) {
        if (existing.name.normalized(QString::NormalizationForm_C).toCaseFolded() != name_key ||
            launch_configuration_key(existing.path, existing.arguments, existing.working_directory) != key)
            continue;
        if (merged.id == 0) {
            merged = existing;
            continue;
        }
        merge_duplicate_application(merged, existing, shortcuts, tags);
    }
    if (merged.id != 0 && merged.configuration_id != configuration_id) {
        copy_discovery_sources(get_connection(), merged.configuration_id, configuration_id);
        foradeck::SqliteStatement update(get_connection(), "UPDATE applications SET configuration_id=? WHERE id=?;");
        update.bind(1, configuration_id);
        update.bind(2, merged.id);
        update.next();
    }
#else
    Q_UNUSED(configuration_id)
    Q_UNUSED(record)
    Q_UNUSED(tags)
#endif
}

void Database::write_discovery_locations(const QVector<app_record> &records, const discovery_control *const control) {
    if (records.isEmpty())
        return;
    const auto current = read();
    QHash<QString, qsizetype> known;
    for (qsizetype row = 0; row < current.applications.size(); ++row)
        known.insert(Application::launch_key(current.applications[row]), row);
    for (const auto &record : records) {
        if (control && control->phase.load() == discovery_phase::cancelling)
            throw DiscoveryCancelled();
        const auto configuration = known.constFind(Application::launch_key(record));
        if (configuration == known.cend())
            continue;
        validate_application(record);
        const auto &existing = current.applications[*configuration];
        const bool moved =
            !record.installation_directory.isEmpty() &&
            normalized_path(record.installation_directory) != normalized_path(existing.installation_directory);
        write_launch_location(
            existing.configuration_id,
            record.installation_directory.isEmpty() ? existing.installation_directory : record.installation_directory,
            !record.icon_path.isEmpty() || moved ? record.icon_path : existing.icon_path,
            !record.executable_path.isEmpty() || moved ? record.executable_path : existing.executable_path);
        write_source(existing.configuration_id, record);
    }
}

catalog_import_result Database::import_records(const QVector<app_record> &records, discovery_control *const control,
                                               const std::function<void(qsizetype, qsizetype)> &progress,
                                               QVector<discovery_issue> *const issues,
                                               const import_conflict_policy policy,
                                               const discovery_changes *const changes) {
    QVector<const app_record *> candidates;
    candidates.reserve(records.size());
    for (const auto &record : records) {
        if (control && control->phase.load() == discovery_phase::cancelling)
            throw DiscoveryCancelled();
        try {
            validate_application(record);
            candidates.append(&record);
        } catch (const std::invalid_argument &error) {
            if (!issues)
                throw;
            issues->append(discovery_issue{record.discovery_source.isEmpty() ? record.path : record.discovery_source,
                                           QString::fromUtf8(error.what())});
        }
    }
    Transaction transaction(get_connection());
    catalog_import_result result;
    removal_snapshot removed;
    if (changes) {
        if (!changes->updates.isEmpty()) {
            write_relocations(changes->updates, {});
            result.updated = changes->updates.size();
        }
        if (!changes->removals.isEmpty()) {
            removed = delete_applications(changes->removals);
            result.removed = removed.catalog.applications.size();
        }
        write_discovery_locations(changes->discovered, control);
    }
    tag_dictionary tags;
    for (qsizetype index = 0; index < candidates.size(); ++index) {
        if (control && control->phase.load() == discovery_phase::cancelling)
            throw DiscoveryCancelled();
        if (progress)
            progress(index, candidates.size());
        const auto &record = *candidates[index];
        const auto configuration_id = foradeck::ensure_launch_configuration(get_connection(), record);
        const auto find_existing_cards = [&] {
            foradeck::SqliteStatement duplicate(get_connection(), R"(
                SELECT a.id,coalesce(d.default_launch_profile,'') FROM applications a
                LEFT JOIN desktop_application d ON d.application_id=a.id WHERE a.configuration_id=?;
            )");
            duplicate.bind(1, configuration_id);
            import_match match;
            while (duplicate.next())
                match.add(duplicate.number(0), duplicate.qtext(1));
            return match;
        };
        auto match = find_existing_cards();
        if (!match.count) {
            consolidate_discovered_application(configuration_id, record, &tags);
            match = find_existing_cards();
        }
        if (match.count) {
            const auto existing_id = match.replacement_id(record.default_launch_profile);
            if (policy == import_conflict_policy::replace_metadata && existing_id) {
                foradeck::SqliteStatement update(get_connection(), "UPDATE applications SET name=? WHERE id=?;");
                update.bind(1, record.name);
                update.bind(2, existing_id);
                update.next();
                write_metadata(existing_id, record, &tags);
                ++result.updated;
                continue;
            }
            ++result.duplicates;
            if (issues)
                issues->append(discovery_issue{
                    record.discovery_source.isEmpty() ? record.path : record.discovery_source,
                    existing_id || policy == import_conflict_policy::skip
                        ? QCoreApplication::translate("Fora.Deck",
                                                      "This launch configuration is already in the library.")
                        : QCoreApplication::translate("Fora.Deck", "No unique matching launch profile. Card skipped."),
                    discovery_issue_kind::duplicate});
            continue;
        }
        write_launch_location(configuration_id, record.installation_directory, record.icon_path,
                              record.executable_path);
        write_source(configuration_id, record);
        foradeck::SqliteStatement insert(get_connection(),
                                         "INSERT INTO applications(name,configuration_id) VALUES(?,?);");
        insert.bind(1, record.name);
        insert.bind(2, configuration_id);
        insert.next();
        const auto id = sqlite3_last_insert_rowid(get_connection());
        write_metadata(id, record, &tags);
        ++result.added;
        if (changes)
            result.added_ids.append(id);
    }
    if (control) {
        // The only cancellation boundary: a request before this point rolls back the entire transaction.
        auto expected = discovery_phase::running;
        if (!control->phase.compare_exchange_strong(expected, discovery_phase::committing))
            throw DiscoveryCancelled();
    }
    if (progress)
        progress(candidates.size(), candidates.size());
    transaction.commit();
    if (result.removed)
        last_removal = std::move(removed);
    return result;
}

namespace {
class RelocationPreview {
    QSet<qint64> shortcuts;
    QHash<QString, QVector<const app_record *>> by_launch;

public:
    explicit RelocationPreview(const catalog_snapshot &catalog) : shortcuts(application_shortcut_ids(catalog)) {
        for (const auto &record : catalog.applications)
            by_launch[Application::launch_key(record)].append(&record);
    }

    void match(const app_record &updated, path_relocation &change) const {
        change.uses_existing_configuration = false;
        change.existing_application_id = 0;
        change.merged_application_id = 0;
        for (const auto *other : by_launch.value(Application::launch_key(updated))) {
            if (other->id == updated.id)
                continue;
            change.uses_existing_configuration = true;
            change.existing_application_id = other->id;
            const auto &survivor = updated.id < other->id ? updated : *other;
            const auto &duplicate = updated.id < other->id ? *other : updated;
            if (combined_application(survivor, duplicate, shortcuts)) {
                change.merged_application_id = survivor.id;
                break;
            }
        }
    }
};

#ifdef Q_OS_LINUX
QString relocation_launch_issue(app_record &record) {
    if (QFileInfo(record.path).suffix() != "desktop")
        return QFileInfo(record.path).isExecutable()
                   ? QString{}
                   : QCoreApplication::translate("Fora.Deck", "The replacement file is not executable.");
    try {
        auto resolved = Application::resolve_application(record.path);
        resolved.arguments = record.arguments;
        resolved.working_directory = record.working_directory;
        const auto default_directory = Application::validate_desktop_launch(resolved);
        if (!default_directory.isEmpty() && !QFileInfo(default_directory).isDir())
            return QCoreApplication::translate("Fora.Deck", "The replacement working directory was not found.");
        record.executable_path = resolved.executable_path;
        record.discovery_source = resolved.discovery_source;
        return {};
    } catch (const std::exception &error) {
        return QString::fromUtf8(error.what());
    }
}
#endif
}

void Database::preview_relocation_merge(const catalog_snapshot &catalog, path_relocation &change) {
    const auto record = std::ranges::find(catalog.applications, change.application_id, &app_record::id);
    if (record == catalog.applications.cend()) {
        change.issue = QCoreApplication::translate("Fora.Deck", "The library changed. Preview path recovery again.");
        return;
    }
    auto updated = *record;
    updated.path = change.new_path;
    updated.working_directory = change.new_directory;
    RelocationPreview(catalog).match(updated, change);
}

QVector<path_relocation>
Database::preview_relocation(const QString &old_root, const QString &new_root,
                             const std::function<bool(const path_relocation &)> &transferred) const {
    if (!QFileInfo(old_root).isAbsolute() || !QFileInfo(new_root).isAbsolute() || !QFileInfo(new_root).isDir())
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck", "Choose an absolute old folder and an existing new folder.")
                .toStdString());
    const auto old_prefix = QDir::cleanPath(QDir::fromNativeSeparators(old_root));
    const auto new_prefix = QDir::cleanPath(QDir::fromNativeSeparators(new_root));
    QVector<path_relocation> result;
    const auto snapshot = read();
    const RelocationPreview preview(snapshot);
    for (const auto &record : snapshot.applications) {
        if (!Application::file_target(record) || (record.available && !transferred))
            continue;
        const auto replacement = replace_path_root(record.path, old_prefix, new_prefix);
        if (replacement == record.path)
            continue;
        path_relocation change{record.id,
                               record.name,
                               record.path,
                               replacement,
                               record.working_directory,
                               replace_path_root(record.working_directory, old_prefix, new_prefix),
                               {}};
        if (transferred && !transferred(change))
            continue;
        auto updated = record;
        updated.path = change.new_path;
        updated.working_directory = change.new_directory;
        if (!QFileInfo(replacement).isFile())
            change.issue = QCoreApplication::translate("Fora.Deck", "The replacement file was not found.");
#ifdef Q_OS_LINUX
        else
            change.issue = relocation_launch_issue(updated);
#endif
        if (change.issue.isEmpty() && !change.new_directory.isEmpty() && !QFileInfo(change.new_directory).isDir())
            change.issue = QCoreApplication::translate("Fora.Deck", "The replacement working directory was not found.");
        preview.match(updated, change);
        result.append(std::move(change));
    }
    return result;
}

void Database::apply_relocation(const QVector<path_relocation> &changes,
                                const std::function<bool(const path_relocation &)> &transferred) {
    if (changes.isEmpty())
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck", "No paths selected for recovery.").toStdString());
    Transaction transaction(get_connection());
    write_relocations(changes, transferred);
    transaction.commit();
}

void Database::write_relocations(const QVector<path_relocation> &changes,
                                 const std::function<bool(const path_relocation &)> &transferred) {
    const auto current = read();
    QSet<qint64> seen;
    for (const auto &change : changes) {
        const auto record = std::find_if(current.applications.cbegin(), current.applications.cend(),
                                         [&](const app_record &item) { return item.id == change.application_id; });
        if (record == current.applications.cend() || record->path != change.old_path ||
            (change.expected_configuration_id &&
             (record->configuration_id != change.expected_configuration_id || record->available)) ||
            record->working_directory != change.old_directory || seen.contains(change.application_id))
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck", "The library changed. Preview path recovery again.")
                    .toStdString());
        seen.insert(change.application_id);
        const bool available = change.expected_configuration_id ? regular_update_target(change.new_path)
                                                                : QFileInfo(change.new_path).isFile();
        if (!change.issue.isEmpty() || !available || (transferred && !transferred(change)))
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck", "A replacement application file is unavailable.")
                    .toStdString());
        auto updated = *record;
        updated.path = change.new_path;
        updated.working_directory = change.new_directory;
        if (change.expected_configuration_id) {
            const auto relocate = [&](const QString &path) {
                return normalized_path(path) == normalized_path(change.old_path)
                           ? change.new_path
                           : replace_path_root(path, change.old_root, change.new_root);
            };
            updated.installation_directory = relocate(record->installation_directory);
            updated.icon_path = relocate(record->icon_path);
            updated.executable_path = relocate(record->executable_path);
            updated.discovery_sources.append(change.new_sources);
        }
#ifdef Q_OS_LINUX
        if (const auto issue = relocation_launch_issue(updated); !issue.isEmpty())
            throw std::invalid_argument(issue.toStdString());
#endif
        validate_application(updated);
        if (!updated.working_directory.isEmpty() && !QFileInfo(updated.working_directory).isDir())
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck", "The replacement working directory was not found.")
                    .toStdString());
        const auto configuration_id = foradeck::ensure_launch_configuration(
            get_connection(), filesystem_path(updated.path), updated.arguments.toStdString(),
            filesystem_path(updated.working_directory));
        write_source(configuration_id, updated);
        if (change.expected_configuration_id)
            merge_launch_location(configuration_id, updated);
        else if (Application::target_kind(updated) == "desktop")
            write_launch_location(configuration_id, updated.installation_directory, updated.icon_path,
                                  updated.executable_path);
        foradeck::SqliteStatement update(get_connection(), "UPDATE applications SET configuration_id=? WHERE id=?;");
        update.bind(1, configuration_id);
        update.bind(2, change.application_id);
        update.next();
    }
    consolidate_duplicate_applications(read(false));
    if (std::ranges::none_of(changes, &path_relocation::expected_configuration_id)) {
        // A newly added card, a changed shortcut or a directory alias can change the actual merge.
        QSet<qint64> expected;
        for (const auto &record : current.applications)
            expected.insert(record.id);
        for (const auto &change : changes)
            if (change.merged_application_id)
                expected.remove(change.merged_application_id == change.application_id ? change.existing_application_id
                                                                                      : change.application_id);
        foradeck::SqliteStatement remaining(get_connection(), "SELECT id FROM applications;");
        bool unexpected = false;
        while (remaining.next())
            if (!expected.remove(remaining.number(0)))
                unexpected = true;
        if (unexpected || !expected.isEmpty())
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck", "The library changed. Preview path recovery again.")
                    .toStdString());
    }
    foradeck::prune_unused_launch_data(get_connection());
    // A removable drive or an individual replacement can disappear during the transaction.
    if (transferred && !std::all_of(changes.cbegin(), changes.cend(), transferred))
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck", "A transferred file changed. Check the transfer again.")
                .toStdString());
}
