#ifndef FORADECK_DATABASE_H
#define FORADECK_DATABASE_H

#include <filesystem>
#include <functional>
#include <memory>
#include <QHash>
#include <QSet>
#include <sqlite3.h>

#include "CatalogTypes.h"

struct discovery_changes {
    QVector<app_record> discovered;
    QVector<qint64> removals;
    QVector<path_relocation> updates{};
};

struct catalog_write_check {
    std::function<void(const catalog_snapshot &)> validate;
    std::function<void()> before_commit;
    bool *committed = nullptr;
};

class Database {
private:
    struct removal_snapshot {
        catalog_snapshot catalog;
        QHash<qint64, qint64> configurations;
    };
    removal_snapshot last_removal;
    removal_snapshot delete_applications(const QVector<qint64> &ids);
    struct tag_dictionary;
    void write_metadata(qint64 id, const app_record &record, tag_dictionary *tags = nullptr);
    void write_launch_location(qint64 configuration_id, const QString &directory, const QString &icon,
                               const QString &executable);
    void merge_launch_location(qint64 configuration_id, const app_record &record);
    void update_filter_tags(const QString &old_name, const QString &new_name);
    void write_source(qint64 configuration_id, const app_record &record);
    void write_discovery_locations(const QVector<app_record> &records, const discovery_control *control);
    void write_relocations(const QVector<path_relocation> &changes,
                           const std::function<bool(const path_relocation &)> &transferred);
    bool merge_duplicate_application(app_record &survivor, const app_record &duplicate, QSet<qint64> &shortcuts,
                                     tag_dictionary *tags = nullptr);
    void consolidate_duplicate_applications(catalog_snapshot snapshot);
    void consolidate_discovered_application(qint64 configuration_id, const app_record &record,
                                            tag_dictionary *tags = nullptr);

    std::filesystem::path file_path;
    std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)> connection{nullptr, &sqlite3_close_v2};

    void execute(const char *sql) const;
    void initialize() const;

public:
    static std::filesystem::path get_database_path();
    explicit Database(const QString &database_path);
    explicit Database(const Database &) = delete;
    Database &operator=(const Database &) = delete;

    std::filesystem::path get_file_path() const { return this->file_path; }

    sqlite3 *get_connection() const noexcept { return this->connection.get(); }

    int schema_version() const;
    bool is_first_run() const;
    void complete_first_run();
    void backup_database(const QString &destination) const;
    static void preview_relocation_merge(const catalog_snapshot &catalog, path_relocation &change);
    QVector<path_relocation>
    preview_relocation(const QString &old_root, const QString &new_root,
                       const std::function<bool(const path_relocation &)> &transferred = {}) const;
    void apply_relocation(const QVector<path_relocation> &changes,
                          const std::function<bool(const path_relocation &)> &transferred = {});
    static void validate_application(const app_record &record);
    static QString restore_backup(const QString &source, const QString &destination);
    catalog_snapshot read(bool check_availability = true) const;
    void consolidate_duplicate_applications();
    qint64 save_application(const app_record &record, const catalog_write_check &check = {});
    void remove_application(qint64 id);
    void remove_applications(const QVector<qint64> &ids, const catalog_write_check &check = {});
    bool can_undo_removal() const { return !last_removal.catalog.applications.isEmpty(); }
    void undo_removal(const catalog_write_check &check = {});
    void update_metadata(const QVector<qint64> &ids, const QStringList &add_tags, const QStringList &remove_tags,
                         int favorite, const catalog_write_check &check = {});
    void save_tag(const QString &old_name, const QString &new_name, const catalog_write_check &check = {});
    void save_filter(const saved_filter &record, const catalog_write_check &check = {});
    void remove_filter(qint64 id, const catalog_write_check &check = {});
    void remove_tag(const QString &name, const catalog_write_check &check = {});
    qint64 save_scenario(const scenario_record &record, const catalog_write_check &check = {});
    void remove_scenario(qint64 id, const catalog_write_check &check = {});
    qint64 save_workspace(const workspace_record &record, const catalog_write_check &check = {});
    void remove_workspace(qint64 id, const catalog_write_check &check = {});
    void save_target_shortcut(bool scenario, qint64 id, const QString &sequence);
    void record_launch(qint64 id);
    void record_file_use(const QString &path);
    void clear_history();
    catalog_import_result import_records(const QVector<app_record> &records, discovery_control *control = nullptr,
                                         const std::function<void(qsizetype, qsizetype)> &progress = {},
                                         QVector<discovery_issue> *issues = nullptr,
                                         import_conflict_policy policy = import_conflict_policy::skip,
                                         const discovery_changes *changes = nullptr);
    QString path() const;
};

#endif //FORADECK_DATABASE_H
