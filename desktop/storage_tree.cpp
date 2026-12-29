#include <algorithm>
#include <QAbstractItemModel>
#include <QApplication>
#include <QComboBox>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QScrollBar>
#include <QStyledItemDelegate>
#include <QtConcurrentRun>
#include <QThreadPool>
#include <QTreeView>
#include <utility>

#include "storage_tree.h"
#include "UiHelpers.h"

namespace {
using namespace storage_survey;
using namespace storage_tree;
using namespace ui_helpers;
enum field {
    name_column,
    logical_column,
    allocated_column,
    files_column,
    folders_column,
    share_column,
    date_column,
    columns
};

QStringView leaf(QStringView path) {
    return path.sliced(path.lastIndexOf('/') + 1);
}

int count(const snapshot &view) {
    return static_cast<int>(view.folders.size());
}

QStringView name(const snapshot &view, int id) {
    const auto n = count(view);
    if (id < n)
        return leaf(view.folders.at(id).name);
    if (id < 3 * n)
        return {};
    const auto index = id - 3 * n;
    return view.compact ? QStringView(view.entries.at(index).name) : leaf(view.files.at(index).path);
}

totals values(const snapshot &view, const layout &nodes, int id) {
    const auto n = count(view);
    if (id < n) {
        const auto &folder = view.folders.at(id);
        return {folder.logical, folder.allocated, folder.files, folder.modified};
    }
    if (id < 2 * n)
        return nodes.groups.at(id - n);
    if (id < 3 * n)
        return {0, view.folders.at(id - 2 * n).own_bytes, 0, 0};
    const auto index = id - 3 * n;
    if (view.compact) {
        const auto &item = view.entries.at(index);
        return item.counted ? totals{item.logical, item.allocated, 1, item.modified} : totals{0, 0, 0, item.modified};
    }
    const auto &item = view.files.at(index);
    return item.counted ? totals{item.revision.size, item.allocated, 1, item.modified} : totals{0, 0, 0, item.modified};
}

qint64 amount(const snapshot &view, const layout &nodes, int id, int column) {
    if (column == folders_column)
        return id < count(view) ? view.folders.at(id).directories : 0;
    const auto value = values(view, nodes, id);
    switch (column) {
    case logical_column:
        return value.logical;
    case files_column:
        return value.files;
    case date_column:
        return value.modified;
    default:
        return value.allocated;
    }
}

void sort_rows(const snapshot &view, layout &nodes, int field, Qt::SortOrder order) {
    const auto n = count(view);
    const auto before = [&](int a, int b) {
        // Keep filesystem overhead last. It is not a file or a directory a user can visit.
        const bool extra_a = a >= 2 * n && a < 3 * n;
        const bool extra_b = b >= 2 * n && b < 3 * n;
        if (extra_a != extra_b)
            return extra_b;
        if (field == name_column) {
            const auto result = name(view, a).compare(name(view, b), Qt::CaseInsensitive);
            if (result)
                return order == Qt::AscendingOrder ? result < 0 : result > 0;
        } else {
            const auto left = amount(view, nodes, a, field);
            const auto right = amount(view, nodes, b, field);
            if (left != right)
                return order == Qt::AscendingOrder ? left < right : left > right;
        }
        return name(view, a) < name(view, b);
    };
    for (auto &level : nodes.children) {
        if (level.size() > 1)
            std::sort(level.begin(), level.end(), before);
        for (int i = 0; i < level.size(); ++i)
            nodes.row[level.at(i)] = i;
    }
}

class NameBar final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        if (!(option.state & (QStyle::State_Selected | QStyle::State_MouseOver))) {
            const auto part = index.siblingAtColumn(share_column).data(Qt::UserRole).toDouble();
            auto bar = option.rect.adjusted(0, 1, 0, -1);
            bar.setWidth(qRound(bar.width() * std::clamp(part, 0., 1.)));
            auto color = option.palette.color(QPalette::Text);
            color.setAlpha(23);
            painter->fillRect(bar, color);
        }
        QStyledItemDelegate::paint(painter, option, index);
    }
};

class ShareBar final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        QStyledItemDelegate::paint(painter, option, index);
        const auto share = index.data(Qt::UserRole);
        if (!share.isValid())
            return;
        const int room = option.rect.width() - option.fontMetrics.horizontalAdvance(QStringLiteral("100.0%")) - 26;
        if (room < 10)
            return;
        QRectF bar(option.rect.left() + 8, option.rect.center().y() - 3, room, 6);
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(Qt::NoPen);
        auto track = option.palette.color(QPalette::Text);
        track.setAlpha(36);
        painter->setBrush(track);
        painter->drawRoundedRect(bar, 3, 3);
        bar.setWidth(room * std::clamp(share.toDouble(), 0., 1.));
        painter->setBrush(option.palette.brush(QPalette::Link));
        painter->drawRoundedRect(bar, 3, 3);
        painter->restore();
    }
};
}

void storage_tree::install_share_bar(QTreeView &tree, int column) {
    tree.setItemDelegateForColumn(column, new ShareBar(&tree));
}

storage_tree::layout storage_tree::prepare(const snapshot &view) {
    layout nodes;
    const auto n = count(view);
    nodes.folders.reserve(n);
    nodes.children.resize(2 * n);
    nodes.groups.resize(n);
    nodes.parent.fill(-1, 3 * n + view.file_count());
    nodes.row.fill(0, nodes.parent.size());
    for (int i = 0; i < n; ++i) {
        const auto &folder = view.folders.at(i);
        nodes.folders.insert(folder.name, i);
        if (folder.name == view.root.path)
            nodes.root = i;
    }
    const auto append = [&](int parent, int id) {
        nodes.parent[id] = parent;
        nodes.children[parent].append(id);
    };
    for (int i = 0; i < n; ++i) {
        const auto &folder = view.folders.at(i);
        if (i != nodes.root) {
            const auto parent = nodes.folders.value(QFileInfo(folder.name).path(), -1);
            if (parent >= 0)
                append(parent, i);
        }
        if (folder.own_bytes)
            append(i, 2 * n + i);
        if (!folder.file_count)
            continue;
        append(i, n + i);
        auto &group = nodes.groups[i];
        nodes.children[n + i].reserve(folder.file_count);
        for (qsizetype j = 0; j < folder.file_count; ++j) {
            const auto id = 3 * n + static_cast<int>(folder.first_file + j);
            append(n + i, id);
            const auto item = values(view, nodes, id);
            group.allocated += item.allocated;
            group.logical += item.logical;
            group.files += item.files;
            group.modified = qMax(group.modified, item.modified);
        }
    }
    sort_rows(view, nodes, allocated_column, Qt::DescendingOrder);
    return nodes;
}

class StorageModel final : public QAbstractItemModel {
    Q_DECLARE_TR_FUNCTIONS(StorageView)
    QTreeView &tree;
    int sorted = allocated_column;
    Qt::SortOrder direction = Qt::DescendingOrder;
    quint64 generation = 0;
    bool sorting = false;
    bool pending = false;

    void reorder(layout result) {
        emit layoutAboutToBeChanged({}, VerticalSortHint);
        const auto old = persistentIndexList();
        nodes = std::move(result);
        QModelIndexList changed;
        changed.reserve(old.size());
        for (const auto &item : old)
            changed.append(node(id(item), item.column()));
        changePersistentIndexList(old, changed);
        emit layoutChanged({}, VerticalSortHint);
    }

    QString size_text(qint64 bytes) const {
        const auto locale = tree.locale();
        if (unit == 0)
            return locale.formattedDataSize(bytes, 1);
        if (unit == 1)
            return locale.toString(bytes) + ' ' + tr("B");
        const auto value = double(bytes) / double(qint64{1} << (10 * (unit - 1)));
        return (value > 0 && value < .01 ? "<" + locale.toString(.01, 'f', 2) : locale.toString(value, 'f', 2)) + ' ' +
               (unit == 2   ? tr("KiB")
                : unit == 3 ? tr("MiB")
                            : tr("GiB"));
    }

    double ratio(int number) const {
        const auto parent = nodes.parent.at(number);
        // The group is a visual aid. An individual file is compared to its containing folder.
        const auto folder = parent < 0 ? number : parent >= count(view) ? nodes.parent.at(parent) : parent;
        const auto total = amount(view, nodes, folder, metric);
        return total > 0 ? double(amount(view, nodes, number, metric)) / double(total) : 0.;
    }

    QString share_text(int number) const {
        const auto fraction = ratio(number);
        const auto locale = tree.locale();
        if (fraction > 0 && fraction < .001)
            return "<" + locale.toString(.1, 'f', 1) + '%';
        return locale.toString(100 * fraction, 'f', 1) + '%';
    }

public:
    snapshot view;
    layout nodes;
    int metric = allocated_column;
    int unit = 0;

    explicit StorageModel(QTreeView &owner) : QAbstractItemModel(&owner), tree(owner) {}

    static int id(const QModelIndex &item) { return item.isValid() ? static_cast<int>(item.internalId()) : -1; }

    QModelIndex node(int number, int column = 0) const {
        return number < 0 || number >= nodes.row.size()
                   ? QModelIndex{}
                   : createIndex(nodes.row.at(number), column, static_cast<quintptr>(number));
    }

    QString path(int number) const {
        const auto n = count(view);
        if (number < 0)
            return {};
        if (number < 3 * n)
            return view.folders.at(number % n).name;
        const auto parent = nodes.parent.at(number) - n;
        return QDir(view.folders.at(parent).name).filePath(name(view, number).toString());
    }

    void replace(const snapshot &result, layout index) {
        beginResetModel();
        // A whole drive may own millions of strings and child lists. Releasing the last
        // references synchronously can block the next navigation even after a scan is over.
        if (nodes.row.size() > 32768)
            QThreadPool::globalInstance()->start([old_view = std::move(view), old_nodes = std::move(nodes)] {});
        view = result;
        nodes = std::move(index);
        ++generation;
        pending = false;
        endResetModel();
        if (sorted != allocated_column || direction != Qt::DescendingOrder)
            sort(sorted, direction);
    }

    void sort(int column, Qt::SortOrder order) override {
        if (column < 0 || column >= columns)
            return;
        sorted = column;
        direction = order;
        ++generation;
        if (nodes.root < 0)
            return;
        const auto key = column == share_column ? metric : column;
        if (nodes.row.size() <= 2048) {
            auto result = nodes;
            sort_rows(view, result, key, order);
            reorder(std::move(result));
            return;
        }
        // Keep only the latest request while a large sort is in flight.
        if (sorting) {
            pending = true;
            return;
        }
        sorting = true;
        auto *watcher = new QFutureWatcher<layout>(this);
        connect(watcher, &QFutureWatcher<layout>::finished, this, [this, watcher, request = generation] {
            watcher->deleteLater();
            sorting = false;
            if (request == generation)
                reorder(watcher->result());
            if (std::exchange(pending, false))
                sort(sorted, direction);
        });
        watcher->setFuture(QtConcurrent::run([result = nodes, source = view, key, order]() mutable {
            sort_rows(source, result, key, order);
            return result;
        }));
    }

    QModelIndex index(int row, int column, const QModelIndex &parent = {}) const override {
        if (column < 0 || column >= columns || row < 0 || row >= rowCount(parent))
            return {};
        return node(parent.isValid() ? nodes.children.at(id(parent)).at(row) : nodes.root, column);
    }

    QModelIndex parent(const QModelIndex &item) const override {
        return item.isValid() ? node(nodes.parent.at(id(item))) : QModelIndex{};
    }

    int columnCount(const QModelIndex & = {}) const override { return columns; }

    int rowCount(const QModelIndex &parent = {}) const override {
        if (!parent.isValid())
            return nodes.root < 0 ? 0 : 1;
        return parent.column() == 0 && id(parent) < nodes.children.size()
                   ? static_cast<int>(nodes.children.at(id(parent)).size())
                   : 0;
    }

    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (orientation != Qt::Horizontal || section < 0 || section >= columns)
            return {};
        if (role == Qt::TextAlignmentRole)
            return int((section == 0 ? Qt::AlignLeft : Qt::AlignRight) | Qt::AlignVCenter);
        if (role != Qt::DisplayRole)
            return {};
        const QStringList names{tr("Name"),    tr("Size"),        tr("Allocated"), tr("Files"),
                                tr("Folders"), tr("% of parent"), tr("Modified")};
        return names.at(section);
    }

    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid())
            return {};
        const auto number = id(index);
        const auto n = count(view);
        const bool folder = number < n;
        const bool group = !folder && number < 2 * n;
        const bool overhead = number >= 2 * n && number < 3 * n;
        const auto column = index.column();
        const bool waiting = folder && view.folders.at(number).pending;
        const bool partial = folder && view.folders.at(number).incomplete;
        if (role == Qt::TextAlignmentRole && column)
            return int(Qt::AlignRight | Qt::AlignVCenter);
        if (role == Qt::DecorationRole && !column) {
            const auto ink = tree.palette().color(folder || group ? QPalette::Link : QPalette::PlaceholderText);
            return appearance::icon(number == nodes.root ? "drive" : folder ? "folder" : "file", ink);
        }
        if (role == Qt::FontRole && (number == nodes.root || (folder && ratio(number) >= .15))) {
            auto font = tree.font();
            font.setWeight(QFont::DemiBold);
            return font;
        }
        if (role == Qt::ForegroundRole && (waiting || overhead))
            return tree.palette().brush(QPalette::PlaceholderText);
        if (role == Qt::ToolTipRole) {
            QString text = QDir::toNativeSeparators(path(number));
            if (waiting)
                text += '\n' + tr("Waiting to scan");
            else {
                const auto row = values(view, nodes, number);
                text += '\n' + tr("Size %1 B · Allocated %2 B")
                                   .arg(tree.locale().toString(row.logical), tree.locale().toString(row.allocated));
                if (row.modified > 0)
                    text += '\n' +
                            tree.locale().toString(QDateTime::fromMSecsSinceEpoch(row.modified), QLocale::ShortFormat);
                if (partial)
                    text += '\n' + tr("Some entries could not be measured.");
                if (number >= 3 * n && !row.files)
                    text += '\n' + tr("Hard link. Space is counted under the first name.");
            }
            return text.toHtmlEscaped();
        }
        if (role != Qt::DisplayRole && role != Qt::UserRole)
            return {};
        if (column == name_column) {
            if (role == Qt::UserRole)
                return path(number);
            if (number == nodes.root)
                return QDir::toNativeSeparators(view.root.path);
            if (group)
                return tr("[Files · %1]").arg(tree.locale().toString(view.folders.at(number - n).file_count));
            if (overhead)
                return tr("Directory data");
            return name(view, number).toString();
        }
        if (waiting)
            return role == Qt::UserRole ? QVariant{} : QVariant(QStringLiteral("…"));
        if (column == share_column) {
            if (role == Qt::UserRole)
                return ratio(number);
            return share_text(number);
        }
        const auto value = amount(view, nodes, number, column);
        if (role == Qt::UserRole)
            return value;
        if (column == logical_column || column == allocated_column)
            return (partial ? QStringLiteral("≥ ") : QString{}) + size_text(value);
        if (column == date_column)
            return value > 0
                       ? tree.locale().toString(QDateTime::fromMSecsSinceEpoch(value).date(), QLocale::ShortFormat)
                       : QStringLiteral("—");
        return tree.locale().toString(value);
    }
};

StorageTree::StorageTree()
    : tree(new QTreeView), model(new StorageModel(*tree)), up(button(tr("Up"), "quiet", "chevron_up")),
      location(label({}, "muted")),
      preview_note(label(tr("The contents of this folder are only shown after a full scan."), "caption")) {
    auto *column = new QVBoxLayout(this);
    column->setContentsMargins(0, 6, 0, 0);
    column->setSpacing(6);
    auto *toolbar = new AdaptiveToolbar;
    up->setObjectName("storage_up");
    toolbar->addWidget(up);
    location->setObjectName("storage_location");
    location->setTextInteractionFlags(Qt::TextSelectableByMouse);
    location->setWordWrap(false);
    location->setMinimumWidth(1);
    location->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    location->installEventFilter(this);
    toolbar->addWidget(location, 1);
    auto *metric = new QComboBox;
    metric->setObjectName("storage_metric");
    metric->setAccessibleName(tr("Calculate shares by"));
    metric->setToolTip(metric->accessibleName());
    metric->addItems({tr("Space on disk"), tr("Size"), tr("Files")});
    toolbar->addWidget(metric);
    auto *units = new QComboBox;
    units->setObjectName("storage_units");
    units->setAccessibleName(tr("Size units"));
    units->setToolTip(units->accessibleName());
    units->addItems({tr("Automatic"), tr("B"), tr("KiB"), tr("MiB"), tr("GiB")});
    toolbar->addWidget(units);
    auto *collapse = button(tr("Collapse"), "quiet", "chevron_up");
    collapse->setObjectName("storage_collapse");
    toolbar->addWidget(collapse);
    column->addLayout(toolbar);

    tree->setObjectName("storage_folders");
    tree->setAccessibleName(tr("Files and folders"));
    tree->setUniformRowHeights(true);
    tree->setAnimated(false);
    tree->setAllColumnsShowFocus(true);
    tree->setExpandsOnDoubleClick(false);
    tree->setSelectionBehavior(QTreeView::SelectRows);
    tree->setEditTriggers(QTreeView::NoEditTriggers);
    tree->setHorizontalScrollMode(QTreeView::ScrollPerPixel);
    tree->setTextElideMode(Qt::ElideMiddle);
    tree->setModel(model);
    tree->header()->setObjectName("storage_header");
    tree->header()->setStretchLastSection(false);
    tree->header()->setSectionResizeMode(QHeaderView::Interactive);
    // Keep the main measure and its share beside the name even when other columns need scrolling.
    tree->header()->moveSection(tree->header()->visualIndex(allocated_column), 1);
    tree->header()->moveSection(tree->header()->visualIndex(share_column), 2);
    tree->sortByColumn(allocated_column, Qt::DescendingOrder);
    tree->setSortingEnabled(true);
    tree->setItemDelegateForColumn(name_column, new NameBar(tree));
    install_share_bar(*tree, share_column);
    column->addWidget(tree, 1);
    // Keep the header out of the click path when drilling into a partial branch.
    column->addWidget(preview_note);

    // Keep the row under the pointer stable through a double-click, dragging or key repeat.
    // A long survey needs only its newest pending tree, even if the user never pauses.
    for (auto *target : std::initializer_list<QWidget *>{tree, tree->viewport(), tree->header()->viewport(),
                                                         tree->verticalScrollBar(), tree->horizontalScrollBar()})
        target->installEventFilter(this);
    settle.setSingleShot(true);
    connect(&settle, &QTimer::timeout, this, [this] {
        if (!deferred)
            return;
        if (QApplication::mouseButtons() != Qt::NoButton) {
            settle.start();
            return;
        }
        auto latest = std::exchange(deferred, {});
        display(latest->first, std::move(latest->second));
    });

    connect(tree, &QTreeView::expanded, this, [this](const QModelIndex &item) { expanded.insert(model->id(item)); });
    connect(tree, &QTreeView::collapsed, this, [this](const QModelIndex &item) { expanded.remove(model->id(item)); });
    connect(tree, &QTreeView::activated, this, [this](const QModelIndex &item) {
        const auto first = item.siblingAtColumn(0);
        if (model->id(first) < count(model->view))
            explore(model->id(first));
        else if (model->hasChildren(first))
            tree->setExpanded(first, !tree->isExpanded(first));
    });
    connect(up, &QPushButton::clicked, this, [this] {
        const auto current = tree->rootIndex();
        if (current.isValid())
            explore(model->id(current.parent()), model->id(current));
    });
    connect(collapse, &QPushButton::clicked, this, [this] {
        tree->collapseAll();
        expanded.clear();
        if (!tree->rootIndex().isValid())
            tree->expand(model->node(model->nodes.root));
    });
    connect(metric, &QComboBox::currentIndexChanged, this, [this](int value) {
        model->metric = value == 1 ? logical_column : value == 2 ? files_column : allocated_column;
        tree->sortByColumn(model->metric, Qt::DescendingOrder);
        tree->viewport()->update();
    });
    connect(units, &QComboBox::currentIndexChanged, this, [this](int value) {
        model->unit = value;
        tree->viewport()->update();
    });
    clear();
}

void StorageTree::apply_scale(const QSettings &settings) {
    minimum_name = appearance::scaled(settings, 216);
    const int widths[]{216, 107, 108, 86, 86, 148, 112};
    for (int i = 0; i < columns; ++i)
        tree->setColumnWidth(i, qMax(appearance::scaled(settings, widths[i]), tree->header()->sectionSizeHint(i)));
    tree->setIndentation(appearance::scaled(settings, 18));
    fit_name();
    tree->viewport()->update();
}

void StorageTree::fit_name() {
    const auto rest = tree->header()->length() - tree->columnWidth(0);
    const int width = qMax(minimum_name, tree->viewport()->width() - rest);
    if (tree->columnWidth(0) != width)
        tree->setColumnWidth(0, width);
}

bool StorageTree::eventFilter(QObject *watched, QEvent *event) {
    if (watched == location && event->type() == QEvent::Resize)
        show_location();
    // The scrollbar range changes before Qt gives the viewport its final width.
    // Changing the header inside that layout pass can trigger another scrollbar update.
    if (event->type() == QEvent::Resize && watched == tree->viewport())
        QTimer::singleShot(0, this, &StorageTree::fit_name);
    if (event->type() == QEvent::MouseButtonPress || event->type() == QEvent::MouseButtonDblClick ||
        event->type() == QEvent::MouseButtonRelease || event->type() == QEvent::Wheel ||
        event->type() == QEvent::KeyPress)
        settle.start(QApplication::doubleClickInterval());
    return QWidget::eventFilter(watched, event);
}

void StorageTree::show_location() {
    const auto scope = tree->rootIndex();
    up->setVisible(scope.isValid());
    bool limited = false;
    if (scope.isValid() && !model->view.measured.isValid()) {
        const auto &folder = model->view.folders.at(model->id(scope));
        limited = (folder.pending || folder.files || folder.directories) &&
                  model->rowCount(scope) <= (folder.own_bytes ? 1 : 0);
    }
    preview_note->setVisible(limited);
    const auto text = scope.isValid() ? QDir::toNativeSeparators(model->path(model->id(scope)))
                                      : tr("Open a folder with Enter or a double-click.");
    location->setToolTip(text.toHtmlEscaped());
    location->setText(location->fontMetrics().elidedText(text, Qt::ElideMiddle, location->width()));
}

void StorageTree::explore(int folder, int selected) {
    if (folder < 0 || folder >= count(model->view))
        return;
    const auto item = model->node(folder);
    const auto root = folder == model->nodes.root ? QModelIndex{} : item;
    tree->setRootIndex(root);
    show_location();
    if (!root.isValid())
        tree->expand(item);
    const auto next = selected >= 0 ? model->node(selected) : model->index(0, 0, item);
    tree->setCurrentIndex(next);
    tree->setFocus();
}

void StorageTree::display(const snapshot &result, storage_tree::layout index) {
    if (settle.isActive() && model->nodes.root >= 0) {
        deferred.emplace(result, std::move(index));
        return;
    }
    // Restore by folder name across previews. IDs change as entries arrive and directories are sorted.
    const auto n = count(model->view);
    const auto next = count(result);
    const auto resolve = [&](int id) {
        if (id < 0 || n == 0)
            return -1;
        if (id < 3 * n) {
            const auto directory = index.folders.value(model->path(id), -1);
            if (directory < 0)
                return -1;
            const auto mapped = directory + id / n * next;
            return mapped == index.root || index.parent.at(mapped) >= 0 ? mapped : -1;
        }
        const auto folder = index.folders.value(model->path(model->nodes.parent.at(id)), -1);
        if (folder < 0)
            return -1;
        const auto file = name(model->view, id);
        for (const auto candidate : index.children.at(folder + next))
            if (name(result, candidate) == file)
                return candidate;
        return folder;
    };
    const auto focus = resolve(model->id(tree->rootIndex()));
    const auto current = resolve(model->id(tree->currentIndex()));
    const int vertical = tree->verticalScrollBar()->value();
    const int horizontal = tree->horizontalScrollBar()->value();
    QSet<int> reopen;
    for (const auto id : std::as_const(expanded))
        if (const auto mapped = resolve(id); mapped >= 0)
            reopen.insert(mapped);
    if (index.root >= 0 && (!n || (model->nodes.root >= 0 && model->nodes.children.at(model->nodes.root).isEmpty())))
        reopen.insert(index.root);
    expanded.clear();
    model->replace(result, std::move(index));
    tree->setRootIndex(model->node(focus));
    for (const auto id : std::as_const(reopen))
        tree->expand(model->node(id));
    if (current >= 0)
        tree->setCurrentIndex(model->node(current));
    tree->verticalScrollBar()->setValue(vertical);
    tree->horizontalScrollBar()->setValue(horizontal);
    show_location();
    fit_name();
}

void StorageTree::clear() {
    settle.stop();
    deferred.reset();
    expanded.clear();
    model->replace({}, {});
    up->hide();
    preview_note->hide();
    location->clear();
}
