#include <algorithm>
#include <QApplication>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QImageReader>
#include <QLocale>
#include <QMimeDatabase>
#include <QtConcurrent/QtConcurrentRun>
#include <QTimer>

#include "appearance.h"
#include "LibraryModel.h"
#include "localization.h"
#include "PathHelpers.h"
#include "PlatformIntegration.h"

namespace {
enum class application_status { running, stopped, drive_unavailable, unavailable };

application_status status_of(const app_record &record) {
    if (record.running)
        return application_status::running;
    if (record.available)
        return application_status::stopped;
    return record.volume_unavailable ? application_status::drive_unavailable : application_status::unavailable;
}

QString icon_cache_key(const app_record &record) {
    if (!record.icon_path.isEmpty() && QFileInfo(record.icon_path).isAbsolute())
        return "image:" + Application::target_kind(record) + ':' + record.icon_path;
    if (const auto path = Application::process_path(record); QFileInfo(path).isAbsolute())
        return "file:" + path;
    return "kind:" + Application::target_kind(record);
}

QImage file_thumbnail(const QString &path) {
    if (!QMimeDatabase{}.mimeTypeForFile(path, QMimeDatabase::MatchExtension).name().startsWith("image/"))
        return {};
    QImageReader reader(path);
    reader.setAutoTransform(true);
    const QSize target(128, 128);
    const auto size = reader.size();
    if (!size.isValid())
        return {};
    if (size.width() > target.width() || size.height() > target.height())
        reader.setScaledSize(size.scaled(target, Qt::KeepAspectRatio));
    auto image = reader.read();
    if (image.width() > target.width() || image.height() > target.height())
        image = image.scaled(target, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    return image;
}
}

LibraryModel::LibraryModel(QObject *const parent) : QAbstractTableModel(parent) {
    icon_pool.setMaxThreadCount(2);
    icon_pool.setExpiryTimeout(5000);
    thumbnail_update.setSingleShot(true);
    thumbnail_update.setInterval(16);
    connect(&thumbnail_update, &QTimer::timeout, this, &LibraryModel::icon_ready);
}

LibraryModel::~LibraryModel() {
    icon_pool.clear();
    icon_pool.waitForDone();
}

int LibraryModel::rowCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : static_cast<int>(records.size());
}

int LibraryModel::columnCount(const QModelIndex &parent) const {
    return parent.isValid() ? 0 : 3;
}

QIcon LibraryModel::fallback_icon(const QString &kind) const {
    const auto cache_key = kind + ':' + qApp->palette().color(QPalette::PlaceholderText).name();
    const auto cached = fallback_icons.constFind(cache_key);
    if (cached != fallback_icons.cend())
        return *cached;
    const auto icon = kind == "steam"        ? QIcon::fromTheme("steam", appearance::icon("library"))
                      : kind == "system_uri" ? QIcon::fromTheme("preferences-system", appearance::icon("settings"))
                      : kind == "aumid" || kind == "executable" || kind == "desktop" ? appearance::icon("app")
                      : kind == "file"                                               ? appearance::icon("file")
                                                                                     : appearance::icon("external");
    fallback_icons.insert(cache_key, icon);
    return icon;
}

QIcon LibraryModel::application_icon(const app_record &record) const {
    return application_icon(record, icon_cache_key(record), Application::target_kind(record));
}

void LibraryModel::refresh_fallback_icons() {
    fallback_icons.clear();
    if (rowCount() > 0)
        emit dataChanged(index(0, 0), index(rowCount() - 1, 0), {Qt::DecorationRole});
}

QIcon LibraryModel::application_icon(const app_record &record, const QString &key, const QString &kind) const {
    if (const auto *icon = icons.object(key))
        return icon->isNull() ? fallback_icon(kind) : *icon;
    request_icon(record, key);
    return fallback_icon(kind);
}

QIcon LibraryModel::file_icon(const QString &path, const qint64 modified, const qint64 size,
                              const qint64 revision) const {
    const auto normalized = normalized_path(path);
    // File metadata is collected by the query worker, never by the paint/data path.
    const auto key = "document:" + QString::number(normalized.size()) + ':' + normalized + ':' +
                     QString::number(modified) + ':' + QString::number(size) + ':' + QString::number(revision);
    if (const auto *icon = icons.object(key))
        return icon->isNull() ? fallback_icon("file") : *icon;
    app_record record;
    record.path = path;
    request_icon(record, key);
    return fallback_icon("file");
}

void LibraryModel::retry_file_icons() {
    for (const auto &key : icons.keys())
        if (key.startsWith("document:") && icons.object(key)->isNull())
            icons.remove(key);
}

void LibraryModel::store_icon(const QString &key, const QImage &image) {
    pending_icons.remove(key);
    // Cache failed reads without capturing a theme-dependent fallback icon.
    icons.insert(key, new QIcon(image.isNull() ? QIcon{} : QIcon(QPixmap::fromImage(image))));
    const bool document = key.startsWith("document:");
    if (waiting_application_icons) {
        // A queue slot is available again. Retry only when an application request was actually deferred.
        waiting_application_icons = false;
        if (!records.isEmpty())
            emit dataChanged(index(0, 0), index(rowCount() - 1, 0), {Qt::DecorationRole});
    } else if (!document)
        for (int row = 0; row < records.size(); ++row)
            if (icon_keys[row] == key)
                emit dataChanged(index(row, 0), index(row, 0), {Qt::DecorationRole});

    // Publish a burst of thumbnails together, without waiting for slow or newly requested files.
    if (document && !pending_icons.isEmpty()) {
        if (!thumbnail_update.isActive())
            thumbnail_update.start();
        return;
    }
    thumbnail_update.stop();
    emit icon_ready();
}

void LibraryModel::request_icon(const app_record &record, const QString &key) const {
    if (key.startsWith("kind:") || pending_icons.contains(key))
        return;
    const auto image_file = key.startsWith("image:");
    const auto document_file = key.startsWith("document:");
    if (pending_icons.size() >= 32) {
        if (!document_file)
            waiting_application_icons = true;
        return;
    }
    const auto path = image_file ? record.icon_path : document_file ? record.path : key.mid(5);
    pending_icons.insert(key);
    auto *self = const_cast<LibraryModel *>(this);
#ifdef Q_OS_LINUX
    // System icon engines use QPixmap and must run on the GUI thread.
    if (!image_file && !document_file) {
        QTimer::singleShot(0, self, [self, key, path] {
            const auto image = QFileInfo(path).isFile() ? desktop_platform::application_icon(path) : QImage{};
            self->store_icon(key, image);
        });
        return;
    }
#endif
    auto *watcher = new QFutureWatcher<QImage>(self);
    connect(watcher, &QFutureWatcher<QImage>::finished, self, [self, watcher, key, path, document_file] {
        auto image = watcher->result();
#ifdef Q_OS_LINUX
        if (document_file && image.isNull())
            image = desktop_platform::application_icon(path);
#else
        Q_UNUSED(path)
        Q_UNUSED(document_file)
#endif
        self->store_icon(key, image);
        watcher->deleteLater();
    });
    watcher->setFuture(QtConcurrent::run(&self->icon_pool, [path, image_file, document_file] {
        if (document_file) {
            auto image = file_thumbnail(path);
#ifdef Q_OS_WIN
            if (image.isNull())
                image = desktop_platform::application_icon(path);
#endif
            return image;
        }
        if (image_file)
            return QImage(path);
        return QFileInfo(path).isFile() ? desktop_platform::application_icon(path) : QImage{};
    }));
}

QVariant LibraryModel::data(const QModelIndex &index, const int requested_role) const {
    if (!index.isValid() || index.row() >= records.size() || index.row() < 0) {
        return {};
    }
    const auto &record = records[index.row()];
    switch (requested_role) {
    case Qt::DisplayRole:
        if (index.column() == 0)
            return record.name;
        if (index.column() == 1)
            return record.tags.join(", ");
        switch (status_of(record)) {
        case application_status::running:
            return QCoreApplication::translate("Fora.Deck", "Running");
        case application_status::stopped:
            return QCoreApplication::translate("Fora.Deck", "Not running");
        case application_status::drive_unavailable:
            return QCoreApplication::translate("Fora.Deck", "Drive unavailable");
        case application_status::unavailable:
            return QCoreApplication::translate("Fora.Deck", "Unavailable");
        }
        return {};
    case Qt::ToolTipRole:
        return record.name + '\n' + QDir::toNativeSeparators(Application::application_path(record)) +
               (process_usage(record).isEmpty() ? QString{} : '\n' + process_usage(record));
    case Qt::DecorationRole:
        if (index.column() == 0)
            return application_icon(record, icon_keys[index.row()], icon_kinds[index.row()]);
        return {};
    case id_role:
        return record.id;
    case record_role:
        return QVariant::fromValue(record);
    case tags_role:
        return record.tags;
    case running_role:
        return record.running;
    case favorite_role:
        return record.favorite;
    case available_role:
        return record.available;
    case process_usage_role:
        return process_usage(record);
    default:
        return {};
    }
}

QVariant LibraryModel::headerData(const int section, const Qt::Orientation orientation,
                                  const int requested_role) const {
    if (orientation == Qt::Horizontal && requested_role == Qt::DisplayRole) {
        return QStringList{QCoreApplication::translate("Fora.Deck", "Application"),
                           QCoreApplication::translate("Fora.Deck", "Tags"),
                           QCoreApplication::translate("Fora.Deck", "Status")}
            .value(section);
    }
    if (orientation == Qt::Horizontal && requested_role == Qt::ToolTipRole) {
        return QCoreApplication::translate("Fora.Deck", "Click to sort. Click again to reverse the order.");
    }
    return {};
}

void LibraryModel::replace(QVector<app_record> applications) {
    beginResetModel();
    records = std::move(applications);
    rows_by_id.clear();
    rows_by_id.reserve(records.size());
    for (int row = 0; row < records.size(); ++row)
        rows_by_id.insert(records[row].id, row);
    searchable_records.clear();
    icon_keys.clear();
    icon_kinds.clear();
    search_tags.clear();
    searchable_records.reserve(records.size());
    icon_keys.reserve(records.size());
    icon_kinds.reserve(records.size());
    search_tags.reserve(records.size());
#if defined(Q_OS_WIN) && QT_VERSION < QT_VERSION_CHECK(6, 11, 2)
    collator = QCollator{};
#else
    name_sort_keys.clear();
    tag_sort_keys.clear();
    name_sort_keys.reserve(records.size());
    tag_sort_keys.reserve(records.size());
    const QCollator collator;
#endif
    for (const auto &record : records) {
        icon_keys.append(icon_cache_key(record));
        icon_kinds.append(Application::target_kind(record));
        (void)fallback_icon(icon_kinds.back());
        const auto local_path = Application::process_path(record);
        const auto file_name = local_path.isEmpty() ? record.path : QFileInfo(local_path).fileName();
        searchable_records.append(SearchQuery::prepare(record.name, file_name, record.tags, record.aliases));
        search_tags.append(record.tags.join(", ").toCaseFolded());
#if !defined(Q_OS_WIN) || QT_VERSION >= QT_VERSION_CHECK(6, 11, 2)
        name_sort_keys.append(collator.sortKey(searchable_records.back().names.front().text));
        tag_sort_keys.append(collator.sortKey(search_tags.back()));
#endif
    }
    endResetModel();
}

int LibraryModel::compare_names(const int left_row, const int right_row) const {
#if defined(Q_OS_WIN) && QT_VERSION < QT_VERSION_CHECK(6, 11, 2)
    return collator.compare(search_name(left_row), search_name(right_row));
#else
    return name_sort_keys[left_row].compare(name_sort_keys[right_row]);
#endif
}

int LibraryModel::compare_tags(const int left_row, const int right_row) const {
#if defined(Q_OS_WIN) && QT_VERSION < QT_VERSION_CHECK(6, 11, 2)
    return collator.compare(tag_names(left_row), tag_names(right_row));
#else
    return tag_sort_keys[left_row].compare(tag_sort_keys[right_row]);
#endif
}

QHash<int, QByteArray> LibraryModel::roleNames() const {
    auto roles = QAbstractTableModel::roleNames();
    roles.insert(id_role, "application_id");
    roles.insert(record_role, "application_record");
    roles.insert(tags_role, "tags");
    roles.insert(running_role, "running");
    roles.insert(favorite_role, "favorite");
    roles.insert(available_role, "available");
    roles.insert(process_usage_role, "process_usage");
    return roles;
}

QString LibraryModel::process_usage(const app_record &record) const {
    if (!record.running)
        return {};
    QStringList values;
    if (show_cpu)
        values.append(QCoreApplication::translate("Fora.Deck", "CPU: %1")
                          .arg(record.cpu_percent < 0 ? QString::fromUtf8("—")
                                                      : QLocale{}.toString(record.cpu_percent, 'f', 1) + '%'));
    if (show_memory)
        values.append(QCoreApplication::translate("Fora.Deck", "RAM: %1")
                          .arg(record.memory_bytes < 0 ? QString::fromUtf8("—")
                                                       : QLocale{}.formattedDataSize(record.memory_bytes, 1)));
    return values.join(QString::fromUtf8(" · "));
}

void LibraryModel::set_process_display(const bool memory, const bool cpu) {
    if (show_memory == memory && show_cpu == cpu)
        return;
    show_memory = memory;
    show_cpu = cpu;
    if (!records.isEmpty())
        emit dataChanged(index(0, 0), index(rowCount() - 1, 2), {process_usage_role, Qt::ToolTipRole});
}

void LibraryModel::update_state(const QVector<app_record> &applications) {
    QHash<qint64, const app_record *> states;
    for (const auto &record : applications)
        states.insert(record.id, &record);
    int first_changed = -1;
    int last_changed = -1;
    for (int row = 0; row < records.size(); ++row) {
        auto &record = records[row];
        const auto *state = states.value(record.id);
        if (state && (record.running != state->running || record.available != state->available ||
                      record.cpu_percent != state->cpu_percent || record.memory_bytes != state->memory_bytes ||
                      record.volume_unavailable != state->volume_unavailable ||
                      record.new_instance_error != state->new_instance_error)) {
            record.running = state->running;
            record.cpu_percent = state->cpu_percent;
            record.memory_bytes = state->memory_bytes;
            record.available = state->available;
            record.volume_unavailable = state->volume_unavailable;
            record.new_instance_error = state->new_instance_error;
            if (first_changed < 0)
                first_changed = row;
            last_changed = row;
        }
    }
    // Let the proxy update ordering once, after the entire state snapshot has been applied.
    if (first_changed >= 0)
        emit dataChanged(
            index(first_changed, 0), index(last_changed, 2),
            {Qt::DisplayRole, running_role, available_role, record_role, process_usage_role, Qt::ToolTipRole});
}

const app_record *LibraryModel::find(const qint64 id) const {
    const auto row = row_for_id(id);
    return row < 0 ? nullptr : &records[row];
}

LibraryFilter::LibraryFilter(QObject *const parent) : QSortFilterProxyModel(parent) {
    setSortCaseSensitivity(Qt::CaseInsensitive);
    setDynamicSortFilter(true);
    sort(0);
}

void LibraryFilter::set_query(const QString &query) {
    if (query_text == query) {
        emit query_changed(query_text);
        return;
    }
    query_text = query;
    this->query = SearchQuery(query);
    query_ranks.clear();
    // Relevance can change even when the set of accepted rows stays the same.
    invalidate();
    emit query_changed(query_text);
}

void LibraryFilter::setSourceModel(QAbstractItemModel *const model) {
    disconnect(reset_connection);
    disconnect(state_connection);
    query_ranks.clear();
    if (model) {
        reset_connection =
            connect(model, &QAbstractItemModel::modelAboutToBeReset, this, [this] { query_ranks.clear(); });
        state_connection =
            connect(model, &QAbstractItemModel::dataChanged, this,
                    [this](const QModelIndex &, const QModelIndex &, const QList<int> &roles) {
                        if (section == "running" && (roles.isEmpty() || roles.contains(LibraryModel::running_role))) {
                            query_ranks.clear();
                            invalidate();
                        }
                    });
    }
    QSortFilterProxyModel::setSourceModel(model);
}

int LibraryFilter::query_rank(const int row) const {
    const auto *model = static_cast<const LibraryModel *>(sourceModel());
    if (query_ranks.size() != model->rowCount()) {
        query_ranks.fill(-1, model->rowCount());
        auto best_rank = -1;
        for (int index = 0; index < model->rowCount(); ++index) {
            const auto &record = model->at(index);
            if ((section == "favorites" && !record.favorite) || (section == "running" && !record.running) ||
                !std::all_of(selected_tags.cbegin(), selected_tags.cend(),
                             [&](const QString &tag) { return has_tag(record.tags, tag); }))
                continue;
            const auto rank = query.rank(model->search_data(index));
            query_ranks[index] = rank;
            if (rank >= 0 && (best_rank < 0 || rank < best_rank))
                best_rank = rank;
        }
        for (auto &rank : query_ranks)
            if (!SearchQuery::accepts_rank(rank, best_rank))
                rank = -1;
    }
    return query_ranks[row];
}

void LibraryFilter::set_section(const QString &value, const QString &tag) {
    set_tag_section(value, tag.isEmpty() ? QStringList{} : QStringList{tag});
}

void LibraryFilter::set_tag_section(const QString &value, const QStringList &tags) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
    beginFilterChange();
#endif
    section = value;
    selected_tags = tags;
    query_ranks.clear();
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
    endFilterChange(Direction::Rows);
#else
    invalidateFilter();
#endif
}

void LibraryFilter::set_sort_mode(const int value, const Qt::SortOrder order) {
    const auto mode = qBound(0, value, 4);
    const bool changed = sort_mode != mode;
    sort_mode = mode;
    const auto column = sort_mode == 3 ? 1 : sort_mode == 4 ? 2 : 0;
    if (sortColumn() != column || sortOrder() != order)
        QSortFilterProxyModel::sort(column, order);
    else if (changed)
        invalidate();
    emit sort_changed(sort_mode, order);
}

void LibraryFilter::sort(const int column, const Qt::SortOrder order) {
    if (column >= 0 && column < 3)
        set_sort_mode(column == 1 ? 3 : column == 2 ? 4 : 0, order);
    else
        QSortFilterProxyModel::sort(column, order);
}

bool LibraryFilter::filterAcceptsRow(const int row, const QModelIndex &parent) const {
    if (parent.isValid())
        return false;
    const auto *model = static_cast<const LibraryModel *>(sourceModel());
    const auto &record = model->at(row);
    if (section == "favorites" && !record.favorite)
        return false;
    if (section == "running" && !record.running)
        return false;
    if (!std::all_of(selected_tags.cbegin(), selected_tags.cend(),
                     [&](const QString &tag) { return has_tag(record.tags, tag); }))
        return false;
    return query_rank(row) >= 0;
}

bool LibraryFilter::lessThan(const QModelIndex &left, const QModelIndex &right) const {
    const auto *model = static_cast<const LibraryModel *>(sourceModel());
    const auto &a = model->at(left.row());
    const auto &b = model->at(right.row());
    const bool ranked_search = query.has_text();
    const bool ascending = sortOrder() == Qt::AscendingOrder;
    if (ranked_search) {
        const auto a_rank = query_rank(left.row());
        const auto b_rank = query_rank(right.row());
        if (a_rank != b_rank)
            return ascending ? a_rank < b_rank : a_rank > b_rank;
    }
    // The proxy reverses comparisons in descending order. Keep search ranking and favorites-first stable.
    if ((ranked_search || sort_mode == 2) && a.favorite != b.favorite)
        return ascending ? a.favorite : b.favorite;
    if (ranked_search) {
        if (a.launch_count != b.launch_count)
            return ascending ? a.launch_count > b.launch_count : a.launch_count < b.launch_count;
        if (a.launch_count > 0 && a.last_launch != b.last_launch)
            return ascending ? a.last_launch > b.last_launch : a.last_launch < b.last_launch;
    }
    if (sort_mode == 3) {
        const auto &a_tags = model->tag_names(left.row());
        const auto &b_tags = model->tag_names(right.row());
        if (a_tags.isEmpty() != b_tags.isEmpty())
            return !a_tags.isEmpty();
        const auto comparison = model->compare_tags(left.row(), right.row());
        if (comparison != 0)
            return comparison < 0;
    }
    if (sort_mode == 4) {
        const auto a_status = status_of(a);
        const auto b_status = status_of(b);
        if (a_status != b_status)
            return a_status < b_status;
    }
    if (sort_mode == 1 && a.last_launch != b.last_launch)
        return a.last_launch > b.last_launch;
    const auto comparison = model->compare_names(left.row(), right.row());
    return comparison == 0 ? a.id < b.id : comparison < 0;
}
