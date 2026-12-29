#ifndef FORADECK_DESKTOP_SERVICE_H
#define FORADECK_DESKTOP_SERVICE_H

#include <atomic>
#include <functional>
#include <map>
#include <QDateTime>
#include <QFuture>
#include <QSet>
#include <QSettings>
#include <QThread>
#include <QThreadPool>
#include <QTimer>

#include "Application.h"
#include "DiscoveryWatch.h"
#include "FileManager.h"
#include "Heartbeat.h"
#include "LibraryModel.h"
#include "OperationTypes.h"
#include "PlatformIntegration.h"
#include "ProfileBackup.h"
#include "UpdateChecker.h"
#include "WorkspaceCoordinator.h"

class AttachmentSet;
class Manager;
class PluginCatalog;

struct desktop_environment {
    std::function<qint64(const app_record &, Application::launch_mode)> launcher = desktop_platform::launch_application;
    std::unique_ptr<WorkspaceWindowBackend> window_backend{};
    decltype(&Heartbeat::sample_processes) process_sampler = &Heartbeat::sample_processes;
    QStringList steam_roots{};
    decltype(&desktop_platform::default_file_application) file_handler = &desktop_platform::default_file_application;
    std::function<QImage(QWidget *, const QRect &)> search_backdrop;
};

class DesktopService : public QObject {
    Q_OBJECT
    Q_PROPERTY(qint64 selection READ selection NOTIFY selection_changed)
    Q_PROPERTY(QString section READ section NOTIFY navigation_changed)
    Q_PROPERTY(bool ready READ is_ready NOTIFY catalog_changed)
private:
    friend class PluginCatalog;
    friend class PluginJavaScriptTest;
    friend class AssistantTest;
    friend class AiService;
    std::shared_ptr<std::atomic<quint64>> catalog_profile_revision = std::make_shared<std::atomic<quint64>>(0);
    std::shared_ptr<std::atomic<quint64>> request_sequence = std::make_shared<std::atomic<quint64>>(0);
    QThread worker_thread;
    Manager *worker;
    std::function<qint64(const app_record &, Application::launch_mode)> launch_application;
    QThreadPool discovery_pool;
    QThread discovery_thread;
    DiscoveryWatch *discovery_watch = nullptr;
    std::shared_ptr<std::atomic_bool> watch_stop = std::make_shared<std::atomic_bool>(false);
    DiscoveryInbox discovery_inbox;
    discovery_sources watched_sources;
    discovery_sources scan_sources;
    bool scan_auto_remove = false;
    bool scan_cleanup = false;
    QSet<discovery_source_kind> incomplete_sources;
    QSet<QString> resolved_invitations;
    QTimer discovery_resume;
    enum class scan_origin { regular, baseline, background, invitations };
    scan_origin current_scan = scan_origin::regular;
    bool baseline_pending = false;
    bool watch_initialized = false;
    bool request_invitations = false;
    bool game_active = false;
    bool sampling_index_load = false;
    discovery_sources enabled_sources() const;
    void refresh_discovery_watch();
    void resume_discovery_watch();
    void save_discovery_inbox();
    void commit_catalog_preview(const QVector<int> &rows, bool remember_exclusions, import_conflict_policy policy,
                                bool ignore);
    void recheck_discovery(const QVector<int> &rows, bool remember_exclusions);
    QThreadPool launch_profile_pool;
    QHash<QString, QVector<launch_profile>> launch_profile_cache;
    QHash<QString, app_record> pending_launch_profiles;
    QStringList launch_profile_queue;
    QStringList launch_profile_order;
    QString active_launch_profile;
    void queue_launch_profiles(const app_record &record, bool priority);
    void next_launch_profiles();
    void warm_launch_profiles();
    std::unique_ptr<WorkspaceCoordinator> workspaces;
    friend void schedule_login_workspace(DesktopService &service);
    quint64 login_workspace_run = 0;
    QTimer scenario_timer;
    QVector<scenario_step> pending_steps;
    QHash<qint64, app_record> scenario_targets;
    QStringList step_states;
    QStringList step_errors;
    qint64 running_scenario_id = 0;
    quint64 scenario_run_generation = 0;
    void clear_stale_scenario_run();
    qint64 pending_scenario_id = 0;
    quint64 scenario_check_sequence = 0;
    QHash<qint64, quint64> scenario_check_requests;
    QHash<qint64, QStringList> scenario_check_results;
    void invalidate_scenario_checks();
    void start_scenario(qint64 id, const QVector<app_record> &checked);
    QString scenario_name;
    qsizetype step_index = 0;
    operation_state scenario_status = operation_state::ready;
    quint64 scenario_request_id = 0;
    std::shared_ptr<std::atomic<quint64>> scenario_generation = std::make_shared<std::atomic<quint64>>(0);
    std::shared_ptr<std::atomic_bool> scenario_authority;
    QSet<qint64> launching;
    QHash<quint64, qint64> workspace_launches;
    operation_state discovery_state = operation_state::ready;
    quint64 discovery_request_id = 0;
    QStringList pending_exclusions;
    quint64 pending_exclusions_request_id = 0;
    QVector<app_record> missing_records;
    std::optional<inventory_choices> pending_inventory;
    bool reviewing_missing = false;
    bool startup_inventory_pending = true;
    bool startup_scan = false;
    void continue_inventory_review();
    discovery_progress scan_progress;
    QString scan_report;
    QVector<app_record> preview_records;
    QVector<discovery_issue> preview_issues;
    QString preview_operation;
    std::map<QString, std::unique_ptr<GlobalHotkey>> target_hotkeys;
    QMap<QString, QKeySequence> registered_target_shortcuts;
    QMap<QString, QKeySequence> refused_target_shortcuts;
    QMap<QString, QString> target_shortcut_errors;
    quint64 pending_shortcut_request = 0;
    QString pending_shortcut_key;
    QKeySequence previous_target_shortcut;
    QKeySequence previous_refused_target_shortcut;
    QString previous_target_shortcut_error;
    std::unique_ptr<GlobalHotkey> previous_target_hotkey;
    void shortcut_registration_failed(GlobalHotkey *source, const QString &key, const QString &message);
    void sync_target_hotkeys();
    bool validate_shortcut_configuration(const QVariantMap &values, const QString &ignore_target,
                                         const QKeySequence &candidate, QString &error) const;
    bool reviewing = false;
    bool undo_available = false;
    QStringList last_removal_exclusions;
    QVector<qint64> selected_ids;
    std::shared_ptr<discovery_control> discovery_cancelled = std::make_shared<discovery_control>();
    operation_state library_status = operation_state::loading;
    quint64 library_request_id = 0;
    operation_error opening_error;
    operation_error last_failure;
    QHash<qint64, QString> launch_failures;
    operation_state profile_status = operation_state::ready;
    quint64 profile_request_id = 0;
    quint64 update_request_id = 0;
    quint64 update_source_request_id = 0;
    int current_schema_version = 0;
    bool first_run = false;
    bool first_run_save_pending = false;
    QSet<quint64> catalog_writes;
    bool restart_pending = false;
    QString library_file;
    qint64 selected_id = 0;
    QString selected_file_path;
    QString selected_file_volume_root;
    QString selected_file_volume_device;
    QString selected_match_detail;
    qint64 selected_match_size = -1;
    qint64 selected_match_modified = 0;
    qint64 selected_match_revision = 0;
    file_search_target search_target = file_search_target::everywhere;
    std::optional<saved_filter> active_folder;
    QString current_section = "library";
    QStringList current_tags;
    void refresh_tag_filter(bool mode_changed = false);
    bool files_selected = false;
    catalog_snapshot snapshot;
    quint64 begin_operation(const QString &operation);
    void publish_result(const operation_result &result);
    quint64 enqueue(const QString &operation, std::function<void(Manager &)> task,
                    operation_error_source source = operation_error_source::sqlite, quint64 request_id = 0);
    quint64 change_application(qint64 id, std::function<void(app_record &)> change);
    void finish_scenario(operation_state state, const operation_error &error = {});
    void next_scenario_step();
    bool begin_catalog_preview(const QString &operation, bool at_startup = false);
    void begin_discovery(bool at_startup, bool additions_only, scan_origin origin = scan_origin::regular,
                         discovery_groups groups = discovery_group::applications | discovery_group::games);
    void present_catalog_preview(QVector<app_record> records, QVector<discovery_issue> issues = {});

public:
    const decltype(&desktop_platform::default_file_application) file_handler;
    const decltype(desktop_environment::search_backdrop) search_backdrop;
    LibraryModel model;
    LibraryFilter filter;
    QSettings settings;
    FileManager *files = nullptr;
    AttachmentSet *attachments = nullptr;
    UpdateChecker updates;
    explicit DesktopService(QObject *parent = nullptr, const QString &profile_path = {},
                            const QString &database_path = {}, std::unique_ptr<WorkspaceCoordinator> coordinator = {},
                            desktop_environment environment = {});
    ~DesktopService() override;
    void start_discovery_watch();
    void set_discovery_game_active(bool running);
    void review_discovery_inbox();
    qsizetype discovery_inbox_size() const { return discovery_inbox.reviewable().size(); }
    bool discovery_has_removals() const { return discovery_inbox.has_removals(); }
    bool is_invitation_review() const { return current_scan == scan_origin::invitations; }
    void ignore_discovery_rows(const QVector<int> &rows);
    void apply_file_settings();
    QStringList approved_content_folders() const;
    bool limit_content_folders() const;
    file_search_target file_target() const { return search_target; }
    bool can_offer_ocr(file_search_target target) const;
    void setup_file_search(QWidget *parent, bool request_ocr = false);
    QString empty_search_hint(file_search_target target, const QString &query = {}) const;
    static QString recognition_status(const QString &query = {});
    qint64 recent_cutoff() const;
    void clear_recent();
    qint64 active_collection() const { return active_folder ? active_folder->id : 0; }
    file_collection collection_options() const {
        return active_folder ? *active_folder->collection : file_collection{};
    }
    void leave_collection();
    void exclude_collection_file(const QString &path);
    void set_collection_paused(qint64 id, bool paused);
    quint64 update_collection(const saved_filter &original, saved_filter edited);
    void remove_collection(const saved_filter &original);
    void set_file_target(file_search_target target);
    operation_state library_state() const { return library_status; }
    const operation_error &last_error() const { return last_failure; }
    const QHash<qint64, QString> &launch_errors() const { return launch_failures; }
    const QVector<app_record> &removal_candidates() const { return missing_records; }
    bool is_ready() const { return library_status == operation_state::ready; }
    bool is_opening() const { return library_status == operation_state::loading; }
    QString library_error() const { return opening_error.user_message; }
    QString library_path() const { return library_file; }
    int schema_version() const { return current_schema_version; }
    bool is_first_run() const { return first_run && !first_run_save_pending; }
    bool saving_catalog() const { return !catalog_writes.isEmpty(); }
    void complete_onboarding();
    void complete_first_run();
    bool profile_busy() const { return profile_status == operation_state::loading || (files && files->is_saving()); }
    bool restart_required() const { return restart_pending; }
    QVector<launch_profile> launch_profiles(const app_record &record);
    bool launch_profiles_pending(const app_record &record) const;
    bool safe_mode() const;
    QString diagnostics_text() const;
    quint64 backup_profile(const QString &path);
    quint64 preview_profile(const QString &path);
    quint64 restore_profile(const QString &path, const QByteArray &fingerprint);
    quint64 export_diagnostics(const QString &path);
    quint64 preview_paths(const QString &old_root, const QString &new_root,
                          const std::function<bool(const path_relocation &)> &transferred = {});
    quint64 recover_paths(const QVector<path_relocation> &changes,
                          const std::function<bool(const path_relocation &)> &transferred = {});
    void restart_application();
    bool reset_settings();
    void retry_library();
    void refresh_availability();
    void open_profile_folder();
    void restore_library(const QString &path);
    bool is_discovering() const { return discovery_state == operation_state::loading; }
    bool is_startup_scan() const { return startup_scan; }
    bool is_cancelling_discovery() const {
        return is_discovering() && discovery_cancelled->phase.load() == discovery_phase::cancelling;
    }
    bool can_cancel_discovery() const {
        return is_discovering() && discovery_cancelled->phase.load() == discovery_phase::running;
    }
    const discovery_progress &discovery_status() const { return scan_progress; }
    QString discovery_report() const { return scan_report; }
    bool is_scenario_active() const { return scenario_status == operation_state::loading || pending_scenario_id != 0; }
    qint64 scenario_run_id() const { return running_scenario_id; }
    const QVector<scenario_step> &scenario_run_steps() const { return pending_steps; }
    QString scenario_step_status(qsizetype index) const;
    QStringList scenario_issues(qint64 id) const;
    bool scenario_checked(qint64 id) const { return scenario_check_results.contains(id); }
    void check_scenario(qint64 id, bool force = false);
    qint64 selection() const { return selected_id; }
    const app_record *selected() const { return model.find(selected_id); }
    const QString &selected_file() const { return selected_file_path; }
    image_sample selected_image() const {
        return {selected_file_path, selected_match_size, selected_match_modified, false, selected_match_revision};
    }
    void select_file(const QString &path, const QString &volume_root = {}, const QString &volume_device = {},
                     const QString &match_detail = {}, qint64 size = -1, qint64 modified = 0, qint64 revision = 0);
    const QString &file_match_detail() const { return selected_match_detail; }
    struct file_details {
        QString type;
        QDateTime modified;
        qint64 size = -1;
        bool available = false;
    };
    QFuture<file_details> inspect_selected_file() const;
    bool selected_file_available() const {
        return files->can_open_match(selected_file_path, selected_file_volume_root, selected_file_volume_device,
                                     !selected_match_detail.isEmpty(), selected_match_size, selected_match_modified,
                                     selected_match_revision);
    }
    const catalog_snapshot &catalog() const { return snapshot; }
    const QVector<qint64> &selections() const { return selected_ids; }
    void select_applications(const QVector<qint64> &ids);
    bool can_undo_removal() const { return undo_available; }
    void remove_applications(const QVector<qint64> &ids);
    void undo_removal();
    quint64 update_metadata(const QVector<qint64> &ids, const QStringList &add_tags, const QStringList &remove_tags,
                            int favorite);
    bool is_reviewing() const { return reviewing; }
    bool is_json_preview() const { return preview_operation == "import"; }
    bool is_scan_preview() const { return preview_operation == "discover"; }
    bool is_removal_preview() const { return reviewing_missing; }
    const QVector<app_record> &catalog_preview() const { return reviewing_missing ? missing_records : preview_records; }
    void keep_missing_applications();
    void apply_catalog_preview(const QVector<int> &rows, bool remember_exclusions,
                               import_conflict_policy policy = import_conflict_policy::skip);
    void preview_files(const QStringList &paths);
    void clear_discovery_exclusions();
    QString section() const { return current_section; }
    bool searching_files() const { return files->is_enabled() && files_selected; }
    void set_searching_files(bool selected);
    bool file_search_active() const {
        return searching_files() && (current_section == "library" || current_section == "favorites");
    }
    QString tag() const { return current_tags.value(0); }
    const QStringList &tags() const { return current_tags; }
    QString saved_filter_query() const;
    void navigate_tags(const QString &section, const QStringList &tags);
    Q_INVOKABLE void select(qint64 id);
    // Only an explicit control in the desktop may offer optional system integration.
    void navigate_from_ui(const QString &section, QWidget *initiator);
    Q_INVOKABLE void navigate(const QString &section, const QString &tag = {});
    Q_INVOKABLE quint64 save_application(app_record record);
    quint64 set_application_favorite(qint64 id, bool favorite);
    quint64 set_application_default_profile(qint64 id, const QString &profile);
    Q_INVOKABLE quint64 resolve_application(const QString &path);
    Q_INVOKABLE void remove_application(qint64 id);
    Q_INVOKABLE quint64 save_tag(const QString &old_name, const QString &new_name);
    Q_INVOKABLE void remove_tag(const QString &name);
    WorkspaceCoordinator &workspace_runs() { return *workspaces; }
    quint64 login_run() const { return login_workspace_run; }
    quint64 capture_workspace();
    quint64 prepare_workspace(qint64 id, qint64 retry_item_id = 0);
    quint64 export_workspace_diagnostics(const QString &path);
    quint64 save_workspace(workspace_record record, std::optional<workspace_record> expected = std::nullopt);
    quint64 remove_workspace(qint64 id);
    Q_INVOKABLE quint64 save_scenario(scenario_record record);
    Q_INVOKABLE void remove_scenario(qint64 id);
    Q_INVOKABLE void run_scenario(qint64 id);
    Q_INVOKABLE void cancel_scenario();
    Q_INVOKABLE void discover(bool at_startup = false);
    Q_INVOKABLE void cancel_discovery();
    Q_INVOKABLE void export_catalog(const QString &path);
    Q_INVOKABLE void import_catalog(const QString &path);
    Q_INVOKABLE void launch(qint64 id, bool new_instance = false, bool scenario = false);
    void terminate_application(qint64 id);
    void sync_process_monitoring();
    quint64 request_launch(qint64 id, bool new_instance = false, bool scenario = false);
    quint64 request_launch_mode(qint64 id, Application::launch_mode mode, bool scenario = false,
                                const QString &profile = {}, const std::optional<one_shot_launch> &once = {});
    quint64 request_launch_profile(qint64 id, const QString &profile);
    Q_INVOKABLE void open_folder(qint64 id);
    quint64 request_application_folder(qint64 id, const std::shared_ptr<std::atomic_bool> &active);
    quint64 save_filter(saved_filter record);
    void remove_filter(qint64 id);
    void apply_filter(const saved_filter &record);
    void clear_filters();
    void clear_history();
    void record_file_use(const QString &path);
    QKeySequence target_shortcut(bool scenario, qint64 id) const;
    bool validate_target_shortcut(bool scenario, qint64 id, const QKeySequence &sequence, QString &error) const;
    bool set_target_shortcut(bool scenario, qint64 id, const QKeySequence &sequence, QString &error,
                             const std::shared_ptr<std::atomic_bool> &active = {});
    bool validate_shortcuts(const QVariantMap &values, QString &error) const;
    void notify(const QString &message);

signals:
    void smart_search_settings_requested();
    void duplicate_check_requested();
    void file_target_changed();
    void collection_changed();
    void processes_sampled(qint64 timestamp_ms);
    void library_open_requested(quint64 request_id);
    void library_restore_requested(quint64 request_id, const QString &path);
    void catalog_changed();
    void catalog_write_finished(bool success);
    void target_shortcuts_changed();
    void launch_profiles_changed(const QString &path);
    void selection_changed();
    void file_selection_changed();
    void selections_changed();
    void undo_removal_changed();
    void catalog_preview_ready();
    void discovery_inbox_changed();
    void discovery_notice(qsizetype pending, qsizetype updated, bool undo);
    void navigation_changed();
    void message(const QString &text);
    void saved_files_notice(const QString &text, bool show_collection_link);
    void operation_changed(const operation_result &result);
    void application_saved(quint64 request_id, qint64 id);
    void application_resolved(quint64 request_id, const QString &requested_path, const app_record &record);
    void workspace_saved(quint64 request_id, qint64 id);
    void workspace_icon_changed(qint64 id);
    void workspace_prepared(qint64 id);
    void workspace_creation_requested();
    void scenario_saved(quint64 request_id, qint64 id);
    void discovery_changed();
    void discovery_progress_changed();
    void discovery_report_changed();
    void applications_discovered(const QVector<qint64> &ids);
    void launch_succeeded();
    void application_launch_finished(qint64 id, const operation_result &result);
    void scenario_changed(const QString &status);
    void scenario_steps_changed();
    void scenario_check_changed(qint64 id);
    void appearance_changed();
    void theme_images_changed();
    void profile_state_changed();
    void profile_preview_ready(quint64 request_id, const QString &path, const profile_manifest &manifest);
    void paths_preview_ready(quint64 request_id, const QVector<path_relocation> &changes);
};

#endif
