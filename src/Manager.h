#ifndef FORADECK_MANAGER_H
#define FORADECK_MANAGER_H

#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QObject>
#include <QStorageInfo>
#include <QTimer>

#include "Application.h"
#include "Database.h"
#include "Heartbeat.h"
#include "OperationTypes.h"
#include "PathHelpers.h"
#include "ProfileBackup.h"
#include "ProfileSchema.h"

// Owns the catalog and its worker-thread lifecycle for both the backend API and GUI.
class Manager : public QObject {
    Q_OBJECT
    QString database_path;
    QElapsedTimer availability_age;
    std::unique_ptr<QFileSystemWatcher> availability_watcher;
    bool availability_invalidated = true;
    // Measured filesystem/volume work dominates large catalogs; process polling stays at 2500 ms.
    static constexpr qint64 availability_interval_ms = 10000;
    static constexpr qsizetype availability_watch_limit = 128;
    std::shared_ptr<std::atomic<quint64>> request_sequence = std::make_shared<std::atomic<quint64>>(0);
    decltype(&Heartbeat::sample_processes) process_sampler = &Heartbeat::sample_processes;
    bool monitor_memory = true;
    bool monitor_cpu = true;
    Heartbeat::process_snapshot previous_processes;
    QElapsedTimer process_age;

public:
    Manager(const QString &database_path, std::shared_ptr<std::atomic<quint64>> request_sequence,
            decltype(&Heartbeat::sample_processes) sampler = &Heartbeat::sample_processes)
        : database_path(database_path), request_sequence(std::move(request_sequence)), process_sampler(sampler) {}
    std::unique_ptr<Database> store;
    catalog_snapshot catalog;
    QTimer *monitor = nullptr;
    QSet<QString> last_running;
    QSet<QString> last_unavailable;
    QSet<QString> last_missing_volumes;
    QStringList known_volume_roots;
    QStringList steam_roots;
    QVariantMap verified_locations;
    operation_state monitor_state = operation_state::ready;
    quint64 monitor_request_id = 0;
    quint64 request_id = 0;
    operation_error_source error_source = operation_error_source::sqlite;
    operation_error task_error;
    bool defer_result = false;

    quint64 next_request_id() { return ++*request_sequence; }

    void initialize(quint64 id);
    void restore(quint64 id, const QString &path);
    void refresh(bool check_updates = false);
    void poll(bool force = false);
    void set_process_monitoring(bool memory, bool cpu);
    void terminate_application(qint64 id);

signals:
    void loaded(const catalog_snapshot &catalog);
    void preview_ready(quint64 request_id, const QVector<app_record> &records, const QVector<discovery_issue> &issues);
    void inventory_ready(quint64 request_id, const QVector<app_record> &records, const QVector<app_record> &removed,
                         const QVector<app_record> &cleanup, const QVector<discovery_issue> &issues,
                         const QVector<path_relocation> &updates);
    void undo_changed(bool available, bool background = false);
    void volumes_observed(const QStringList &roots);
    void locations_observed(const QVariantMap &locations);
    void location_changed(const QString &path);
    void schema_changed(int version);
    void first_run_loaded(bool first_run);
    void profile_inspected(quint64 request_id, const QString &path, const profile_manifest &manifest);
    void paths_inspected(quint64 request_id, const QVector<path_relocation> &changes);
    void profile_replaced(const QString &recovery_path, bool previous_autostart);
    void state_changed(const QVector<app_record> &applications);
    void processes_sampled(qint64 timestamp_ms);
    void result(const operation_result &result);
    void resolved(quint64 request_id, const QString &requested_path, const app_record &record);
    void application_saved(quint64 request_id, qint64 id);
    void workspace_saved(quint64 request_id, qint64 id);
    void scenario_saved(quint64 request_id, qint64 id);
    void tag_renamed(const QString &old_name, const QString &new_name);
    void launched(qint64 id, const operation_result &result, launch_context context, qint64 process_id = 0);
    void notification(const QString &message);
    void discovery_report_ready(const QString &report);
    void applications_discovered(const QVector<qint64> &ids);
    void background_discovery_applied(qsizetype updated, qsizetype removed);
    void discovery_dismissed(const QStringList &targets);

private:
    bool recover_package_updates();
    bool cleanup_candidate(const app_record &record) const;
    discovery_changes prepare_discovery_changes(const inventory_choices &inventory, const discovery_control &control);

public:
    void save_application(const app_record &record, const catalog_write_check &check = {});
    void resolve_application(const QString &path);
    void remove_applications(const QVector<qint64> &ids, bool remember = true, const catalog_write_check &check = {});
    void undo_removal(const catalog_write_check &check = {});
    void update_metadata(const QVector<qint64> &ids, const QStringList &add_tags, const QStringList &remove_tags,
                         int favorite, const catalog_write_check &check = {});
    void save_filter(const saved_filter &record, const catalog_write_check &check = {});
    void remove_filter(qint64 id, const catalog_write_check &check = {});
    void save_tag(const QString &old_name, const QString &new_name, const catalog_write_check &check = {});
    void remove_tag(const QString &name, const catalog_write_check &check = {});
    void save_workspace(const workspace_record &record, const catalog_write_check &check = {});
    void remove_workspace(qint64 id, const catalog_write_check &check = {});
    void save_scenario(const scenario_record &record, const catalog_write_check &check = {});
    static QStringList scenario_issues(const scenario_record &record, const QVector<app_record> &applications);
    void remove_scenario(qint64 id, const catalog_write_check &check = {});
    void export_catalog(const QString &path, const QString &settings_path = {});
    void import_catalog(const QString &path);
    void clear_history();
    void preview_profile(const QString &path);
    void preview_paths(const QString &old_root, const QString &new_root,
                       const std::function<bool(const path_relocation &)> &transferred = {});
    void recover_paths(const QVector<path_relocation> &changes,
                       const std::function<bool(const path_relocation &)> &transferred = {});
    void launch_record(qint64 id, Application::launch_mode mode, launch_context context,
                       const std::shared_ptr<std::atomic<quint64>> &token,
                       const std::function<qint64(const app_record &, Application::launch_mode)> &launch_action,
                       const QString &profile = {}, const std::optional<workspace_browser_set> &browser_set = {},
                       const std::optional<one_shot_launch> &once = {});
    void execute(quint64 id, const QString &operation, const std::function<void(Manager &)> &task,
                 operation_error_source source);
    void preview_files(const QStringList &paths, const std::shared_ptr<discovery_control> &cancelled);
    void review_inventory(const discovery_inventory &inventory, const std::shared_ptr<discovery_control> &cancelled,
                          bool remove_without_icons = false);
    void apply_catalog_preview(const QVector<app_record> &applications, QVector<discovery_issue> issues,
                               const std::shared_ptr<discovery_control> &cancelled, import_conflict_policy policy,
                               const std::function<void(qsizetype, qsizetype)> &report_progress, bool quiet = false,
                               const std::optional<inventory_choices> &inventory = {});
    void backup_profile(const QString &path, const QString &database_path, const QString &settings_path,
                        bool settings_ok);
    void restore_profile(const QString &path, const QString &database_path, const QString &settings_path,
                         const QByteArray &fingerprint, bool settings_ok, quint64 library_id, bool old_autostart);
    void export_diagnostics(const QString &path, const QByteArray &report, const QString &settings_path = {});
    Manager() = default;
};

#endif //FORADECK_MANAGER_H
