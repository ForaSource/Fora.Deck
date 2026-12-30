#ifndef FORADECK_FILE_MANAGER_H
#define FORADECK_FILE_MANAGER_H

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <QCache>
#include <QFutureWatcher>
#include <QObject>
#include <QSet>
#include <QStringList>
#include <QThread>
#include <QThreadPool>
#include <QTimer>
#include <QVariantMap>
#include <QVector>

#include "CatalogTypes.h"
#include "ContentIndex.h"
#include "ProcessingBudget.h"
#include "SearchQuery.h"

namespace content_queue {
class Requests;
}
class ContentModels;
class ContentWorker;
class FileWatch;
class QFileInfo;
struct sqlite3;
namespace archive {
struct report;
}
namespace search_query {
struct file_expression;
}

namespace file_index {
// A necessary condition only. Every surviving name still goes through the full matcher.
struct name_lookup {
    QByteArray predicate;
    QStringList parameters;
    name_lookup(const QString &text, const QString &mask, const std::optional<QString> &exact);
};
}

struct file_match {
    QString path;
    QString name;
    int rank = 0;
    bool saved = false;
    bool available = true;
    qint64 use_count = 0;
    qint64 last_used = 0;
    int location = 2;
    int depth = 0;
    QStringList tags{};
    bool favorite = false;
    qint64 modified = 0;
    qint64 size = -1;
    QString extension{};
    qint64 added = 0;
    QString volume_root{};
    QString volume_device{};
    float image_score = 0;
    qint64 moment_ms = -1;
    QString excerpt{};
    QVector<qint64> moments{};
    int text_position = 0;
    qint64 speech_ms = -1;
    QString context{};
    QVector<QPair<int, int>> highlights{};
    QString phrase{};
    qint64 revision = 0;
    qint64 recent_ms = 0;
    qint64 created = 0;
    bool directory = false;
    std::optional<bool> empty_directory{};
    bool by_content() const { return image_score > 0 || !excerpt.isEmpty(); }
};
Q_DECLARE_METATYPE(QVector<file_match>)

enum class file_search_mode { off, basic, full, selected };
using file_search_callback = std::function<void(quint64, QVector<file_match>)>;

struct content_settings {
    bool enabled = true;
    QStringList roots{};
    bool paused = false;
    QVariantMap volumes{};
    bool follow_files = false;
    content_features features{};
    bool manual = false;
    bool operator==(const content_settings &) const = default;
};

struct content_scope {
    QString database;
    QString key;
    QStringList roots;
    QStringList exclusions;
    QVariantMap volumes{};
    QHash<QString, int> depths{};
    content_features features{};
    QSet<QString> fresh{};
    QSet<QString> retry{};
    bool changed_only = false;
    std::shared_ptr<content_queue::Requests> requests{};
    bool allows(const QString &path) const;
};

struct file_index_source {
    QString root;
    int depth = -1;
    QString volume_root;
    QString volume_device;
    qint64 attempted = 0;
    qint64 completed = 0;
    QString state;
    QStringList unavailable_directories;
    bool journaled = false;
};

struct file_save_result {
    // Inspection returns paths eligible to add. Saving returns paths committed by this request.
    QStringList added;
    QStringList already_saved;
    QHash<QString, QString> rejected;
    QString error;
};

class FileManager : public QObject {
    Q_OBJECT
    friend class FileManagerFixture;
    using scan_provider = std::function<QPair<QStringList, QStringList>()>;
    static thread_local scan_provider scan_sources;
    scan_provider source_provider = scan_sources;
    std::function<void(const QString &)> inspect_index_path;
    QString profile_directory;
    QString database_path;
    bool moving = false;
    QThreadPool migration_pool;
    bool storage_offline = false;
    bool offline_reported = false;
    void initialize_index();
    void change_location(const QString &folder, bool rebuild);
    QStringList custom_roots;
    QStringList excluded_paths;
    QStringList hidden_recent;
    qint64 recent_cutoff = 0;
    QThread watch_thread;
    FileWatch *watch = nullptr;
    std::shared_ptr<std::atomic<quint64>> watch_generation = std::make_shared<std::atomic<quint64>>(0);
    QSet<QString> fresh_paths;
    QSet<QString> retry_paths;
    bool refresh_pending = false;
    bool full_refresh = true;
    std::shared_ptr<content_queue::Requests> requests;
    bool watch_limit = false;
    QStringList waiting_files;
    int writing_files = 0;
    void stop_watching();
    void watch_folders();
    content_settings content;
    ContentModels *model_files;
    QThreadPool content_pool;
    QThreadPool text_pool;
    std::shared_ptr<ContentWorker> language;
    QTimer session_idle;
    void release_sessions();
    std::shared_ptr<processing_budget::Runtime> budget = std::make_shared<processing_budget::Runtime>();
    processing_budget::Governor governor;
    processing_budget::reading load;
    processing_budget::preferences limits;
    bool game_detected = false;
    bool boosted = false;
    void update_budget(bool was_paused, bool new_sample = false);
    std::atomic<quint64> content_generation{0};
    content_progress progress;
    QString analysis_error;
    bool analyzing = false;
    bool manual_pending = false;
    bool waiting_for_idle = false;
    bool game_running = false;
    bool clearing = false;
    void refresh_content();
    void reset_content(bool clear);
    std::shared_ptr<const archive::report> duplicate_check;
    void search_names(const search_query::file_expression &expression, quint64 request, QObject *receiver,
                      file_search_callback completed, std::shared_ptr<std::atomic<quint64>> field_generation,
                      const QHash<QString, usage_record> &usage, const QStringList &tags, bool favorites_only,
                      int limit, int sort_mode, const file_collection &collection, file_search_target target,
                      std::optional<QString> exact_name = {});
    file_search_mode mode = file_search_mode::off;
    QString scope;
    QVariantMap metadata;
    QSet<QString> saved_keys;
    QThreadPool scan_pool;
    QThreadPool query_pool;
    QThreadPool recent_pool;
    // Accessed only by the single query worker; duplicate filenames share prepared search data.
    std::shared_ptr<QCache<QString, SearchQuery::SearchableData>> search_cache =
        std::make_shared<QCache<QString, SearchQuery::SearchableData>>(20000);
    QTimer refresh;
    QTimer progress_timer;
    QTimer source_poll;
    bool checking_sources = false;
    bool checking_links = false;
    std::shared_ptr<std::atomic<quint64>> scan_generation = std::make_shared<std::atomic<quint64>>(0);
    std::shared_ptr<std::atomic<quint64>> query_generation = std::make_shared<std::atomic<quint64>>(0);
    std::shared_ptr<std::atomic<quint64>> indexed = std::make_shared<std::atomic<quint64>>(0);
    bool scanning = false;
    int pending_saves = 0;
    QStringList initial_paths;
    QVariantMap query_volumes;
    QVariantMap saved_volumes;
    std::atomic_bool saved_synchronized{false};
    void synchronize_saved(sqlite3 *db);
    struct save_operation {
        file_save_result outcome;
        QStringList paths;
        QHash<QString, QString> replacements{};
        QVariantMap volumes{};
    };
    QList<QFutureWatcher<save_operation> *> pending_writes;
    void publish_save(const save_operation &result, bool closing = false);
    void queue_save(QObject *receiver, std::function<void(file_save_result)> completed,
                    std::function<save_operation()> write);
    bool rescan_pending = false;
    bool pending_volume_change = false;
    QString state;
    qint64 last_refresh = 0;
    QVector<file_index_source> source_states;
    void load_source_states();
    void start_scan(const QStringList &only_roots = {}, bool allow_volume_change = false, bool use_service = true);
    void check_sources();
    void verify_cached_links();
    void schedule_refresh();

public:
    static constexpr int default_result_limit = 200;
    static constexpr int max_result_limit = 5000;

    explicit FileManager(const QString &profile_directory, const QStringList &saved_paths = {},
                         QObject *parent = nullptr, const QVariantMap &volumes = {});
    ~FileManager() override;
    void configure(file_search_mode selected_mode, const QStringList &roots = {}, const QStringList &exclusions = {},
                   content_settings analysis = {});
    content_scope analysis_scope() const;
    static QString content_volume(const QString &path);
    static QString content_phrase(const QString &query);
    void remember_duplicates(const archive::report &report);
    bool has_duplicate_check() const { return bool(duplicate_check); }
    static QVector<file_match> merge_content(QVector<file_match> names, QVector<file_match> contents, int limit,
                                             int sort_mode);
    ContentModels *models() const { return model_files; }
    bool content_available() const;
    bool indexing_names() const { return scanning || checking_links || rescan_pending; }
    bool indexing_contents() const { return analyzing; }
    QString content_error() const { return analysis_error; }
    void set_recent_filter(const QStringList &hidden_folders, qint64 cleared_at_ms);
    static qint64 file_revision(const QString &path);
    bool content_paused() const { return content.paused || manual_pending; }
    bool background_paused() const { return waiting_for_idle || game_running || governor.current().suspended; }
    void set_background_pause(bool game, bool waiting, bool other_game = false);
    void set_processing_limits(const processing_budget::preferences &value);
    void sample_processing(processing_budget::reading sample);
    const auto &processing_load() const { return load; }
    const auto &processing_allocation() const { return governor.current(); }
    const auto &processing_options() const { return limits; }
    QSet<quint32> processing_children() const { return budget->children(); }
    bool needs_sample() const;
    bool accelerating() const { return boosted; }
    void accelerate(bool enabled);
    content_progress analysis_progress() const { return progress; }
    QString content_status() const;
    void pause_content(bool paused);
    void clear_content_index();
    bool is_enabled() const { return mode != file_search_mode::off && !moving && !storage_offline; }
    bool moving_indexes() const { return moving; }
    QString index_database() const { return database_path; }
    void move_indexes(const QString &folder);
    void reconnect_indexes();
    void rebuild_indexes();
    static file_search_mode mode_from_setting(const QString &value);
    void rescan();
    void refresh_after_service_install();
    void rescan_source(const QString &path);
    void prioritize(const QString &path);
    bool limited_watch() const { return watch_limit; }
    QStringList settling_paths() const { return waiting_files; }
    int settling_count() const { return writing_files; }
    void shutdown();
    QStringList persisted_saved_paths() const;
    const QSet<QString> &saved_path_keys() const { return saved_keys; }
    const QVariantMap &saved_volume_bindings() const { return saved_volumes; }
    bool confirm_saved_volume(const QString &path, const std::function<bool(bool)> &confirm);
    void search(const QString &text, quint64 request, QObject *receiver, file_search_callback completed,
                std::shared_ptr<std::atomic<quint64>> field_generation, const QHash<QString, usage_record> &usage = {},
                const QStringList &tags = {}, bool favorites_only = false, int limit = 30, int sort_mode = 0,
                file_search_target target = file_search_target::names, file_search_callback preview = {},
                image_sample sample = {}, const file_collection &collection = {});
    void search_exact_name(const QString &name, quint64 request, QObject *receiver, file_search_callback completed,
                           std::shared_ptr<std::atomic<quint64>> field_generation,
                           const QHash<QString, usage_record> &usage, int limit);
    static QVector<file_match> filter_matches(const QString &text, QVector<file_match> matches,
                                              const file_collection &collection = {});
    static int compare_file_order(const QString &left_extension, qint64 left_added, const QString &right_extension,
                                  qint64 right_added, int sort_mode);
    void directory_dates(const QString &request, QObject *receiver,
                         std::function<void(QHash<QString, qint64>)> completed);
    auto directory_date_reader() const
        -> std::function<QHash<QString, qint64>(const QStringList &, const std::function<bool()> &)>;
    auto directory_name_reader() const -> std::function<QStringList(const QFileInfo &)>;
    static bool excludes_path(const QString &path, const QStringList &exclusions);
    void saved_files(QObject *receiver, std::function<void(QVector<file_match>)> completed,
                     const QHash<QString, usage_record> &usage = {});
    void set_saved(const QString &path, bool saved);
    void inspect_saved_files(QStringList paths, QObject *receiver, std::function<void(file_save_result)> completed);
    void save_files(QStringList paths, QObject *receiver, std::function<void(file_save_result)> completed);
    // The verifier runs on the query worker. Missing originals must never be opened during recovery.
    void replace_saved_paths(QHash<QString, QString> replacements, std::function<bool(const QString &)> verified,
                             QObject *receiver, std::function<void(file_save_result)> completed);
    void update_saved_files(QStringList paths, bool saved, QObject *receiver,
                            std::function<void(file_save_result)> completed = {},
                            std::shared_ptr<std::atomic_bool> active = {});
    static QString saved_path_identity(const QString &path);
    void restore_metadata(const QVariantMap &values);
    const QVariantMap &metadata_values() const { return metadata; }
    QStringList tags_for(const QString &path) const;
    static QStringList normalized_tags(const QStringList &tags);
    bool is_favorite(const QString &path) const;
    void update_metadata(const QString &path, const QStringList &tags, bool favorite);
    QStringList tag_names() const;
    void rename_tag(const QString &old_name, const QString &new_name);
    bool is_saving() const { return moving || pending_saves > 0; }
    QString status() const { return state; }
    QString diagnostics_text() const;
    const QVector<file_index_source> &sources() const { return source_states; }
    static bool supports_file_extension(const QString &extension);
    static bool accepts_file(const QString &path);
    static bool can_open(const QString &path, const QString &volume_root = {}, const QString &volume_device = {});
    bool can_open_match(const QString &path, const QString &root, const QString &device, bool content_match,
                        qint64 size, qint64 modified, qint64 revision = 0) const;
    static QStringList volume_roots();
signals:
    void processing_changed();
    void content_status_changed();
    void content_index_changed();
    void content_pause_changed(bool paused);
    void changed();
    void configuration_changed();
    void busy_changed();
    void saved_paths_changed(const QStringList &paths);
    void metadata_changed();
    void status_changed();
    void index_refreshed();
    void error(const QString &message);
};
#endif
