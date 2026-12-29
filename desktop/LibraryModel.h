#ifndef FORADECK_LIBRARY_MODEL_H
#define FORADECK_LIBRARY_MODEL_H

#include <QAbstractTableModel>
#include <QCache>
#include <QCollator>
#include <QIcon>
#include <QImage>
#include <QSet>
#include <QSortFilterProxyModel>
#include <QThreadPool>
#include <QTimer>

#include "CatalogTypes.h"
#include "SearchQuery.h"

class LibraryModel : public QAbstractTableModel {
    Q_OBJECT
private:
    QVector<app_record> records;
    QHash<qint64, int> rows_by_id;
    QVector<SearchQuery::SearchableData> searchable_records;
    QVector<QString> icon_keys;
    QVector<QString> icon_kinds;
    mutable QHash<QString, QIcon> fallback_icons;
    QStringList search_tags;
#if defined(Q_OS_WIN) && QT_VERSION < QT_VERSION_CHECK(6, 11, 2)
    // Older Windows Qt sort keys can compare uninitialized bytes.
    QCollator collator;
#else
    QVector<QCollatorSortKey> name_sort_keys;
    QVector<QCollatorSortKey> tag_sort_keys;
#endif
    struct cached_icon {
        QIcon icon;
        QSize image_size;
        bool retry;
    };
    mutable QCache<QString, cached_icon> icons{16 * 1024 * 1024};
    mutable QSet<QString> pending_icons;
    QSet<QString> invalidated_icons;
    QThreadPool icon_pool;
    QTimer thumbnail_update;
    mutable bool waiting_application_icons = false;
    bool show_memory = true;
    bool show_cpu = true;
    QIcon fallback_icon(const QString &kind) const;
    QIcon application_icon(const app_record &record, const QString &key, const QString &kind) const;
    void request_icon(const app_record &record, const QString &key) const;
    void invalidate_icon_failure(const QString &key);
    void store_icon(const QString &key, const QImage &image, QSize image_size, bool retry);

public:
    enum role {
        id_role = Qt::UserRole + 1,
        record_role,
        tags_role,
        running_role,
        favorite_role,
        available_role,
        process_usage_role
    };
    explicit LibraryModel(QObject *parent = nullptr);
    ~LibraryModel() override;
    int rowCount(const QModelIndex &parent = {}) const override;
    int columnCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role = Qt::DisplayRole) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override;
    QHash<int, QByteArray> roleNames() const override;
    void replace(QVector<app_record> applications);
    void update_state(const QVector<app_record> &applications);
    void set_process_display(bool memory, bool cpu);
    QString process_usage(const app_record &record) const;
    QIcon application_icon(const app_record &record) const;
    QIcon file_icon(const QString &path, qint64 modified, qint64 size, qint64 revision = 0,
                    QSize *image_size = nullptr) const;
    void retry_file_icons();
    void refresh_fallback_icons();
    int row_for_id(qint64 id) const { return rows_by_id.value(id, -1); }
    const app_record *find(qint64 id) const;
    const app_record &at(const int row) const { return records[row]; }
    const SearchQuery::SearchableData &search_data(const int row) const { return searchable_records[row]; }
    const QString &search_name(const int row) const { return search_data(row).names.front().text; }
    const QString &search_path(const int row) const { return search_data(row).file_name.text; }
    const QString &tag_names(const int row) const { return search_tags[row]; }
    int compare_names(int left_row, int right_row) const;
    int compare_tags(int left_row, int right_row) const;
    const QVector<app_record> &applications() const { return records; }

signals:
    void icon_ready();
};

class LibraryFilter : public QSortFilterProxyModel {
    Q_OBJECT
private:
    SearchQuery query;
    QString query_text;
    mutable QVector<int> query_ranks;
    QMetaObject::Connection reset_connection;
    QMetaObject::Connection state_connection;
    int query_rank(int row) const;
    QString section = "library";
    QStringList selected_tags;
    int sort_mode = 0;

protected:
    bool filterAcceptsRow(int row, const QModelIndex &parent) const override;
    bool lessThan(const QModelIndex &left, const QModelIndex &right) const override;

public:
    explicit LibraryFilter(QObject *parent = nullptr);
    void setSourceModel(QAbstractItemModel *model) override;
    QString text() const { return query_text; }
    int sort_mode_value() const { return sort_mode; }
    void set_query(const QString &query);
    void set_section(const QString &value, const QString &tag = {});
    void set_tag_section(const QString &value, const QStringList &tags);
    void set_sort_mode(int value, Qt::SortOrder order = Qt::AscendingOrder);
    void sort(int column, Qt::SortOrder order = Qt::AscendingOrder) override;

signals:
    void query_changed(const QString &text);
    void sort_changed(int mode, Qt::SortOrder order);
};

#endif
