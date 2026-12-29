#ifndef FORADECK_SEARCH_RESULTS_H
#define FORADECK_SEARCH_RESULTS_H

#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <QCoreApplication>
#include <QDateTime>
#include <QDirIterator>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QLineEdit>
#include <QTimer>
#include <QTreeView>

#include "FileManager.h"
#include "LibraryModel.h"
#include "PathHelpers.h"
#include "SearchQuery.h"

class DesktopService;
class SearchResultModel;
class QMenu;
class QDialog;
struct search_entry {
    enum class kind {
        application,
        file,
        working_file,
        indexed_name,
        directory,
        calculation,
        message,
        open_folder,
        workspace
    };
    kind type = kind::file;
    QString title;
    QString path;
    qint64 application_id = 0;
    bool saved = false;
    int rank = 0;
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
    bool available = true;
    QString volume_root{};
    QString volume_device{};
    qint64 workspace_id = 0;
    QString match_detail{};
    QString excerpt{};
    QVector<qint64> moments{};
    qint64 speech_ms = -1;
    qint64 revision = 0;
    int text_position = 0;
    QString location_label{};
    QString context{};
    QVector<QPair<int, int>> highlights{};
    QString phrase{};
    bool indexed_directory = false;
    bool is_file() const { return type == kind::file || type == kind::working_file; }
    // A name can own the file search selection without granting any access to its contents.
    bool reveal_only() const { return type == kind::indexed_name || indexed_directory; }
    bool is_file_result() const {
        return is_file() || type == kind::indexed_name || type == kind::directory || type == kind::open_folder;
    }
    qint64 first_moment() const { return speech_ms >= 0 ? speech_ms : moments.value(0, -1); }
    bool operator==(const search_entry &) const = default;
};

namespace search_results {
int layout_message(QPainter *painter, const QFont &font, const QRect &area, QString text);
search_entry file_entry(const file_match &match, bool compact = false, bool similar = false);
bool reveal_name(DesktopService &service, const search_entry &entry);
QIcon decoration(const QModelIndex &index, bool selected, const QColor &text_color);
bool paint_match(QPainter &painter, const QModelIndex &index, const QRect &area, const QPalette &palette,
                 const QColor &secondary);

// Bound memory and metadata I/O per keystroke; a final action explains partial results.
inline constexpr int result_limit = 50;
inline constexpr int scan_limit = 20000;
using directory_date_callback =
    std::function<QHash<QString, qint64>(const QStringList &, const std::function<bool()> &)>;

inline QVector<search_entry> directory_entries(const QString &request,
                                               const std::shared_ptr<std::atomic<quint64>> &generation,
                                               const quint64 expected, const QHash<QString, usage_record> &usage = {},
                                               const QSet<QString> &saved_paths = {},
                                               const bool working_files_only = false, const QVariantMap &metadata = {},
                                               const QStringList &required_tags = {}, const bool favorites_only = false,
                                               const QHash<QString, qint64> &added_dates = {}, const int sort_mode = 0,
                                               const directory_date_callback &read_dates = {},
                                               const std::function<QStringList(const QFileInfo &)> &read_name = {}) {
    const auto cancelled = [&] { return generation->load() != expected; };
    if (cancelled())
        return {};
    auto path = request;
#ifdef Q_OS_WIN
    if (path.size() == 2 && path[1] == ':')
        path += '/';
#endif
    const QFileInfo target(path);
    QString prefix;
    if (!target.isDir()) {
        if (path.endsWith('/'))
            return {
                {search_entry::kind::message, QCoreApplication::translate("Fora.Deck", "Folder unavailable"), {}, 0}};
        prefix = target.fileName();
        path = target.absolutePath();
    }
    const QDir directory(path);
    if (!directory.exists() || !QFileInfo(path).isReadable())
        return {{search_entry::kind::message, QCoreApplication::translate("Fora.Deck", "Folder unavailable"), {}, 0}};
    const auto ordered = [working_files_only, sort_mode](const search_entry &left, const search_entry &right,
                                                         const bool rank_results) {
        if (rank_results && left.rank != right.rank)
            return left.rank < right.rank;
        if (working_files_only &&
            (left.type == search_entry::kind::directory) != (right.type == search_entry::kind::directory))
            return left.type == search_entry::kind::directory;
        if (working_files_only) {
            if (const auto comparison = FileManager::compare_file_order(left.extension, left.added, right.extension,
                                                                        right.added, sort_mode))
                return comparison < 0;
            if (sort_mode == 1) {
                const auto comparison = QString::compare(left.title, right.title, Qt::CaseInsensitive);
                if (comparison)
                    return comparison < 0;
            }
            if (sort_mode == 2 && left.last_used != right.last_used)
                return left.last_used > right.last_used;
            if (sort_mode == 4) {
                const auto comparison =
                    QString::compare(left.tags.join(','), right.tags.join(','), Qt::CaseInsensitive);
                if (comparison)
                    return comparison < 0;
            }
        }
        if (left.favorite != right.favorite)
            return left.favorite;
        if (left.saved != right.saved)
            return left.saved;
        if (left.use_count != right.use_count)
            return left.use_count > right.use_count;
        if (left.last_used != right.last_used)
            return left.last_used > right.last_used;
        if ((left.type == search_entry::kind::directory) != (right.type == search_entry::kind::directory))
            return left.type == search_entry::kind::directory;
        const auto comparison = QString::compare(left.title, right.title, Qt::CaseInsensitive);
        return comparison == 0 ? left.title < right.title : comparison < 0;
    };
    const auto better = [&](const search_entry &left, const search_entry &right) { return ordered(left, right, true); };
    const auto pattern = search_query::file_pattern(prefix);
    QDirIterator iterator(path, QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    QVector<search_entry> entries;
    entries.reserve(result_limit + 1);
    int scanned = 0;
    bool limited = false;
    const auto consider = [&](search_entry entry) {
        // Keep the best bounded subset, independent of enumeration order within the scanned portion.
        const auto position = std::lower_bound(entries.begin(), entries.end(), entry, better);
        entries.insert(position, std::move(entry));
        if (entries.size() > result_limit) {
            entries.removeLast();
            limited = true;
        }
    };
    // Fetch dates only for matching candidates from this scan, before ranking the bounded subset.
    constexpr int batch_size = 256;
    QVector<search_entry> batch;
    QStringList keys;
    const auto flush = [&] {
        if (keys.isEmpty() || cancelled())
            return;
        const auto dates = read_dates(keys, cancelled);
        for (qsizetype i = 0; i < batch.size() && !cancelled(); ++i) {
            batch[i].added = dates.value(keys.at(i), batch[i].added);
            consider(std::move(batch[i]));
        }
        keys.clear();
        batch.clear();
    };
    while (iterator.hasNext()) {
        if (cancelled())
            return {};
        if (scanned == scan_limit) {
            limited = true;
            break;
        }
        iterator.next();
        ++scanned;
        const auto name = iterator.fileName();
        if (pattern ? !pattern->match(name.normalized(QString::NormalizationForm_C)).hasMatch()
                    : !name.startsWith(prefix, Qt::CaseInsensitive))
            continue;
        const auto file = iterator.fileInfo();
        search_entry entry{file.isDir() ? search_entry::kind::directory : search_entry::kind::file, name,
                           file.absoluteFilePath(), 0};
        if (working_files_only && !file.isDir()) {
            if (FileManager::supports_file_extension(file.suffix())) {
                if (!FileManager::accepts_file(entry.path))
                    continue;
            } else {
                const auto volume = read_name ? read_name(file) : QStringList{};
                if (volume.size() != 2)
                    continue;
                entry.type = search_entry::kind::indexed_name;
                entry.volume_root = volume.first();
                entry.volume_device = volume.last();
                entry.match_detail = QCoreApplication::translate("Fora.Deck", "Show in folder");
            }
        }
        const auto key = normalized_path(entry.path);
        entry.modified = file.lastModified().toMSecsSinceEpoch();
        entry.size = file.size();
        if (!file.isDir())
            entry.revision = FileManager::file_revision(entry.path);
        entry.extension = file.isDir() ? QString{} : file.suffix().toCaseFolded();
        entry.added = added_dates.value(key);
        const auto properties = metadata.value(key).toMap();
        entry.tags = properties.value("tags").toStringList();
        entry.favorite = properties.value("favorite").toBool();
        if (!file.isDir() && ((favorites_only && !entry.favorite) ||
                              !std::all_of(required_tags.cbegin(), required_tags.cend(),
                                           [&](const auto &tag) { return has_tag(entry.tags, tag); })))
            continue;
        const auto history = usage.value(key);
        entry.saved = saved_paths.contains(key);
        entry.use_count = history.count;
        entry.last_used = history.last_used;
        entry.rank = pattern || prefix.isEmpty() || name.compare(prefix, Qt::CaseInsensitive) == 0 ? 0 : 1;
        if (read_dates && !file.isDir()) {
            keys.append(key);
            batch.append(std::move(entry));
            if (keys.size() == batch_size)
                flush();
        } else
            consider(std::move(entry));
    }
    flush();
    if (cancelled())
        return {};
    if (working_files_only)
        std::sort(entries.begin(), entries.end(),
                  [&](const auto &left, const auto &right) { return ordered(left, right, false); });
    if (limited)
        entries.append({search_entry::kind::open_folder,
                        QCoreApplication::translate("Fora.Deck", "Results limited. Open folder"),
                        directory.absolutePath(), 0});
    return entries;
}
}

class SearchResults : public QTreeView {
    Q_OBJECT
public:
    enum class quick_mode { all, applications, files };

private:
    DesktopService &service;
    QLineEdit &input;
    bool compact;
    bool file_workspace;
    SearchResultModel *results;
    QFutureWatcher<QVector<search_entry>> path_watcher;
    std::shared_ptr<std::atomic<quint64>> generation = std::make_shared<std::atomic<quint64>>(0);
    QString pending_path;
    quint64 active_generation = 0;
    bool special = false;
    bool filter_issue = false;
    bool source_query = false;
    bool files_enabled = false;
    std::optional<bool> mixed_override;
    struct quick_choice {
        qint64 folder;
        quick_mode mode;
        file_search_target target;
    };
    std::optional<quick_choice> local_choice;
    bool mixed = false;
    bool search_active = true;
    int sort_mode = 0;
    QTimer file_delay;
    image_sample sample;
    QString previous_text;
    QAction *sample_action = nullptr;
    void reset_sample(bool restore);
    struct file_query {
        QString text;
        QStringList tags;
        bool favorites_only;
        int limit;
        file_search_target target;
        image_sample sample{};
        file_collection collection{};
        bool operator==(const file_query &) const = default;
    };
    std::optional<file_query> rendered_file_query;
    QVector<search_entry> application_entries;
    QVector<file_match> file_matches;
    file_query current_file_query() const;
    void invalidate_content();
    void configure_files();
    void update_files();
    void update_entries(bool refine_files = true);
    bool path_busy = false;
    quint64 pending_launch = 0;
    QMenu *action_menu = nullptr;
    QDialog *preview = nullptr;
    void update_query(bool debounce_files = false);
    void update_applications();
    void sync_file_selection(const QModelIndex &index);
    void update_columns();
    int message_height(const QString &text) const;
    void read_path();
    void replace_entries(QVector<search_entry> entries);
    QAbstractItemView *active_view();

protected:
    virtual bool open_path(const QString &path);
    bool eventFilter(QObject *object, QEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

public:
    SearchResults(DesktopService &service, QLineEdit &input, bool compact, QWidget *parent = nullptr,
                  bool file_workspace = false);
    ~SearchResults() override;
    bool handles_query() const { return special; }
    bool mixed_search() const { return mixed; }
    bool files_only() const { return files_enabled && !mixed; }
    file_search_target file_target() const;
    bool showing_recent() const;
    void set_quick_mode(quick_mode mode);
    void set_quick_target(file_search_target target);
    void apply_quick_mode();
    void set_search_active(bool active);
    void activate_current();
    void show_actions();
    void show_preview();
    QWidget *action_bar(QWidget *parent);
    search_entry selected_file_entry() const;
    bool reveals_selection() const;
    bool has_sample() const { return !sample.path.isEmpty(); }
    image_sample current_sample() const { return sample; }
    QString query_without_sample() const { return has_sample() ? previous_text : input.text(); }
    void set_file_query(const QString &text, const image_sample &image);
    void find_similar(const QString &path, bool external = false);
    void toggle_favorite();
    int result_count() const;
    void set_sort_mode(int mode);

signals:
    void mode_changed();
    void sample_changed();
    void layout_changed();
    void sort_requested(int mode);
    void height_changed();
    void application_activated();
    void workspace_activated();
    void dismissed();
};

#endif
