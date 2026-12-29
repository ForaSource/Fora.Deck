#ifndef FORADECK_STORAGE_TREE_H
#define FORADECK_STORAGE_TREE_H

#include <optional>
#include <QCoreApplication>
#include <QHash>
#include <QTimer>
#include <QWidget>
#include <utility>

#include "StorageSurvey.h"

class QLabel;
class QPushButton;
class QSettings;
class QTreeView;
class StorageModel;

namespace storage_tree {
struct totals {
    qint64 logical = 0;
    qint64 allocated = 0;
    qint64 files = 0;
    qint64 modified = 0;
};

// IDs address directories, their file groups, their directory data, then individual files.
// The snapshot owns the strings. Sorting changes only the order and the inverse row lookup.
struct layout {
    QHash<QString, int> folders;
    QVector<QVector<int>> children;
    QVector<totals> groups;
    QVector<int> parent, row;
    int root = -1;
};
layout prepare(const storage_survey::snapshot &result);
void install_share_bar(QTreeView &tree, int column);
}

class StorageTree final : public QWidget {
    Q_DECLARE_TR_FUNCTIONS(StorageView)
    QTreeView *tree;
    StorageModel *model;
    QPushButton *up;
    QLabel *location;
    QLabel *preview_note;
    QSet<int> expanded;
    int minimum_name = 0;
    QTimer settle;
    std::optional<std::pair<storage_survey::snapshot, storage_tree::layout>> deferred;

    void explore(int folder, int selected = -1);
    void show_location();
    void fit_name();

protected:
    bool eventFilter(QObject *watched, QEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;

public:
    StorageTree();
    void display(const storage_survey::snapshot &result, storage_tree::layout index);
    void clear();
    void apply_scale(const QSettings &settings);
};

#endif
