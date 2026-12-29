#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileInfo>
#include <QHeaderView>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QScreen>
#include <QScrollBar>
#include <QStyledItemDelegate>
#include <QTableWidget>
#include <QTimer>
#include <QWindow>

#include "CatalogReview.h"
#include "DesktopService.h"
#include "editors.h"
#include "UiHelpers.h"

namespace {
using namespace ui_helpers;

class CatalogReviewDelegate : public QStyledItemDelegate {
public:
    CatalogReviewDelegate(QTableWidget *table, const LibraryModel &model, QVector<app_record> records,
                          const bool wrap_path, const int padding)
        : QStyledItemDelegate(table), table(table), model(model), records(std::move(records)), wrap_path(wrap_path),
          padding(padding) {}

    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        if (!wrap_path || index.column() != 2)
            return QStyledItemDelegate::sizeHint(option, index);
        const auto width = table->columnWidth(index.column());
        const auto text_width = qMax(1, width - 2 * padding);
        const auto text = index.data(Qt::DisplayRole).toString();
        const auto bounds = option.fontMetrics.boundingRect(0, 0, text_width, 0, path_flags, text);
        return {width, bounds.height() + 2 * padding};
    }

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        if (!wrap_path || index.column() != 2) {
            QStyledItemDelegate::paint(painter, option, index);
            return;
        }
        auto background = option;
        initStyleOption(&background, index);
        background.text.clear();
        table->style()->drawControl(QStyle::CE_ItemViewItem, &background, painter, table);
        const auto color = option.state.testFlag(QStyle::State_Selected) ? QPalette::HighlightedText : QPalette::Text;
        painter->save();
        painter->setFont(background.font);
        painter->setPen(background.palette.color(color));
        painter->drawText(option.rect.adjusted(padding, padding, -padding, -padding), path_flags,
                          index.data(Qt::DisplayRole).toString());
        painter->restore();
    }

protected:
    void initStyleOption(QStyleOptionViewItem *option, const QModelIndex &index) const override {
        QStyledItemDelegate::initStyleOption(option, index);
        if (index.column() == 0) {
            option->icon = model.application_icon(records.at(index.row()));
            option->features |= QStyleOptionViewItem::HasDecoration;
        }
    }

private:
    static constexpr int path_flags = int(Qt::AlignLeft | Qt::AlignVCenter) | Qt::TextWrapAnywhere;
    QTableWidget *table;
    const LibraryModel &model;
    const QVector<app_record> records;
    const bool wrap_path;
    const int padding;
};

QDialog *make_dialog(const ui_context &context, const QString &title) {
    auto *dialog = new QDialog(context.window);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(title);
    dialog->setWindowModality(Qt::WindowModal);
    prepare_dialog(dialog, context, {900, 650}, {480, 360});
    return dialog;
}

}

void show_catalog_review(const ui_context &context) {
    auto *service = static_cast<DesktopService *>(context.service);
    if (!service->is_reviewing())
        return;
    const bool removal = service->is_removal_preview();
    const bool scan = service->is_scan_preview();
    const bool invitations = service->is_invitation_review() && !removal;
    const auto records = service->catalog_preview();
    const bool single_invitation = invitations && records.size() == 1;
    auto *dialog =
        make_dialog(context, removal ? QCoreApplication::translate("Fora.Deck", "Uninstalled applications")
                             : scan  ? QCoreApplication::translate("Fora.Deck", "New applications")
                                     : QCoreApplication::translate("Fora.Deck", "Review applications before import"));
    dialog->setObjectName("catalog_review");
    prepare_dialog(dialog, context, {800, 300}, {480, 180});
    auto *layout = new QVBoxLayout(dialog);
    if (invitations) {
        const auto margin = appearance::scaled(*context.settings, 18);
        layout->setContentsMargins(margin, margin, margin, margin);
        layout->setSpacing(appearance::scaled(*context.settings, 12));
        layout->addWidget(label(
            QCoreApplication::translate(
                "Fora.Deck",
                "Later keeps this list in the library menu (…). Ignore hides the selected apps from future scans."),
            "muted"));
    }
    if (removal)
        layout->addWidget(label(QCoreApplication::translate(
            "Fora.Deck",
            "These applications appear to have been uninstalled. Remove the checked entries from the library? "
            "Their paths will be checked again before removal.")));
    auto *search = new QLineEdit;
    search->setPlaceholderText(QCoreApplication::translate("Fora.Deck", "Search name, source or target"));
    search->setAccessibleName(search->placeholderText());
    search->setClearButtonEnabled(true);
    search->setVisible(!single_invitation);
    layout->addWidget(search);
    auto *tools = new QHBoxLayout;
    auto *all = button(QCoreApplication::translate("Fora.Deck", "Select all"));
    auto *none = button(QCoreApplication::translate("Fora.Deck", "Clear selection"));
    auto *count = label({}, "muted");
    for (QWidget *control : QList<QWidget *>{all, none, count})
        control->setVisible(!single_invitation);
    tools->addWidget(all);
    tools->addWidget(none);
    tools->addWidget(count, 1);
    layout->addLayout(tools);
    auto *table = new QTableWidget(static_cast<int>(records.size()), 5);
    table->setObjectName("catalog_review_table");
    table->setHorizontalHeaderLabels({QCoreApplication::translate("Fora.Deck", "Name"),
                                      removal ? QCoreApplication::translate("Fora.Deck", "Reason for removal")
                                              : QCoreApplication::translate("Fora.Deck", "Source"),
                                      QCoreApplication::translate("Fora.Deck", "Target"),
                                      QCoreApplication::translate("Fora.Deck", "Launch arguments"),
                                      QCoreApplication::translate("Fora.Deck", "Working directory")});
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    const auto icon_size = appearance::scaled(*context.settings, 22);
    table->setIconSize({icon_size, icon_size});
    table->setItemDelegate(
        new CatalogReviewDelegate(table, service->model, records, scan, appearance::scaled(*context.settings, 8)));
    QObject::connect(&service->model, &LibraryModel::icon_ready, table->viewport(), qOverload<>(&QWidget::update));
    table->verticalHeader()->hide();
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    table->horizontalHeader()->setStretchLastSection(!scan);
    table->setColumnWidth(0, appearance::scaled(*context.settings, 220));
    table->setColumnWidth(1, appearance::scaled(*context.settings, 160));
    table->setColumnWidth(2, appearance::scaled(*context.settings, 250));
    if (scan || removal) {
        table->setColumnHidden(1, true);
        table->setColumnHidden(3, true);
        table->setColumnHidden(4, true);
        table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
    }
    if (scan) {
        table->setShowGrid(false);
        table->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        table->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
        table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Fixed);
        table->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    }
    if (removal) {
        table->setColumnHidden(1, false);
        table->setColumnWidth(1, appearance::scaled(*context.settings, 300));
    }
    QHash<QString, import_match> known;
    for (const auto &record : service->catalog().applications)
        known[Application::launch_key(record)].add(record.id, record.default_launch_profile);
    bool ambiguous_matches = false;
    for (int row = 0; row < records.size(); ++row) {
        const auto &record = records[row];
        const auto match = known.constFind(Application::launch_key(record));
        auto *name = new QTableWidgetItem(record.name);
        name->setFlags(name->flags() | Qt::ItemIsUserCheckable);
        name->setCheckState(removal ? Qt::Unchecked : Qt::Checked);
        if (match != known.cend() && !removal) {
            if (service->is_json_preview() && !match->replacement_id(record.default_launch_profile)) {
                ambiguous_matches = true;
                name->setCheckState(Qt::Unchecked);
                name->setFlags(name->flags() & ~Qt::ItemIsUserCheckable);
                name->setToolTip(QCoreApplication::translate(
                    "Fora.Deck", "Several cards match. No unique profile was found, so replacement will be skipped."));
            } else {
                name->setToolTip(
                    QCoreApplication::translate("Fora.Deck", "This launch configuration is already in the library."));
            }
        }
        table->setItem(row, 0, name);
        auto target = QDir::toNativeSeparators(Application::application_path(record));
        if (Application::target_kind(record) == "steam")
            target = "Steam AppID " + record.path + (target.isEmpty() ? QString{} : " · " + target);
        if (scan && !removal) {
            if (!record.arguments.isEmpty())
                target += "\n" + QCoreApplication::translate("Fora.Deck", "Arguments: %1").arg(record.arguments);
            if (!record.working_directory.isEmpty() &&
                record.working_directory != QFileInfo(record.path).absolutePath())
                target += "\n" + QCoreApplication::translate("Fora.Deck", "Working directory: %1")
                                     .arg(QDir::toNativeSeparators(record.working_directory));
        }
        const QStringList values{removal ? record.removal_reason
                                 : record.discovery_source.isEmpty()
                                     ? QCoreApplication::translate("Fora.Deck", "JSON catalog")
                                     : record.discovery_source,
                                 target, record.arguments, QDir::toNativeSeparators(record.working_directory)};
        for (int column = 1; column < 5; ++column) {
            auto *item = new QTableWidgetItem(values[column - 1]);
            item->setToolTip(item->text());
            table->setItem(row, column, item);
        }
    }
    layout->addWidget(table, 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    auto *confirm = buttons->button(QDialogButtonBox::Ok);
    confirm->setProperty(removal ? "danger" : "primary", true);
    auto *cancel = buttons->button(QDialogButtonBox::Cancel);
    auto *ignore = invitations ? buttons->addButton(QCoreApplication::translate("Fora.Deck", "Ignore selected"),
                                                    QDialogButtonBox::ActionRole)
                               : nullptr;
    const auto update_count = [=] {
        int selected = 0;
        int visible = 0;
        for (int row = 0; row < table->rowCount(); ++row) {
            selected += table->item(row, 0)->checkState() == Qt::Checked;
            visible += !table->isRowHidden(row);
        }
        count->setText(QCoreApplication::translate("Fora.Deck", "Selected: %1 / %2. Shown: %3.")
                           .arg(selected)
                           .arg(table->rowCount())
                           .arg(visible));
        if (removal || invitations)
            confirm->setEnabled(selected > 0);
        if (ignore)
            ignore->setEnabled(selected > 0);
    };
    QObject::connect(table, &QTableWidget::itemChanged, dialog, [=] { update_count(); });
    const auto set_visible_checked = [=](const Qt::CheckState state) {
        const QSignalBlocker blocker(table);
        for (int row = 0; row < table->rowCount(); ++row)
            if (!table->isRowHidden(row) && table->item(row, 0)->flags().testFlag(Qt::ItemIsUserCheckable))
                table->item(row, 0)->setCheckState(state);
        update_count();
    };
    QObject::connect(all, &QPushButton::clicked, dialog, [=] { set_visible_checked(Qt::Checked); });
    QObject::connect(none, &QPushButton::clicked, dialog, [=] { set_visible_checked(Qt::Unchecked); });
    all->setToolTip(QCoreApplication::translate(
        "Fora.Deck", "Applies to the visible search results. Hidden rows keep their selection."));
    none->setToolTip(all->toolTip());
    QObject::connect(search, &QLineEdit::textChanged, dialog, [=](const QString &text) {
        const auto query = text.trimmed();
        // Repainting every changed row stalls the review when a large catalog is filtered.
        const bool repaint = table->updatesEnabled();
        if (repaint)
            table->setUpdatesEnabled(false);
        for (int row = 0; row < table->rowCount(); ++row) {
            bool matches = query.isEmpty();
            for (int column = 0; !matches && column < table->columnCount(); ++column)
                matches = table->item(row, column)->text().contains(query, Qt::CaseInsensitive);
            table->setRowHidden(row, !matches);
        }
        if (repaint)
            table->setUpdatesEnabled(true);
        update_count();
    });
    auto *policy = new QComboBox;
    policy->addItems({QCoreApplication::translate("Fora.Deck", "Skip matches (default)"),
                      QCoreApplication::translate("Fora.Deck", "Replace matching card details")});
    policy->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Conflict policy"));
    policy->setVisible(service->is_json_preview());
    layout->addWidget(policy);
    if (service->is_json_preview()) {
        auto notice = QCoreApplication::translate(
            "Fora.Deck", "Replaces names, search aliases, tags, favorites and default launch profiles.");
        if (ambiguous_matches)
            notice += ' ' + QCoreApplication::translate("Fora.Deck", "Replacement skips ambiguous matches.");
        auto *details = label(notice, "muted");
        details->hide();
        layout->addWidget(details);
        policy->setItemData(1, notice, Qt::ToolTipRole);
        QObject::connect(policy, &QComboBox::currentIndexChanged, dialog, [=](int index) {
            details->setVisible(index == 1);
            policy->setAccessibleDescription(index == 1 ? notice : QString{});
        });
    }
    auto *remember = new QCheckBox(
        QCoreApplication::translate("Fora.Deck", "Hide unchecked applications from future scans after confirming"));
    remember->setChecked(!invitations);
    remember->setVisible(scan && !removal && !invitations);
    layout->addWidget(remember);
    confirm->setText(removal ? QCoreApplication::translate("Fora.Deck", "Remove selected")
                     : scan  ? QCoreApplication::translate("Fora.Deck", "Add selected")
                             : QCoreApplication::translate("Fora.Deck", "Import selected"));
    cancel->setText(removal       ? QCoreApplication::translate("Fora.Deck", "Keep all")
                    : invitations ? QCoreApplication::translate("Fora.Deck", "Later")
                                  : QCoreApplication::translate("Fora.Deck", "Cancel"));
    layout->addWidget(buttons);
    if (removal) {
        confirm->setAutoDefault(false);
        cancel->setDefault(true);
    }
    const auto selected_rows = [table] {
        QVector<int> rows;
        for (int row = 0; row < table->rowCount(); ++row)
            if (table->item(row, 0)->checkState() == Qt::Checked)
                rows.append(row);
        return rows;
    };
    if (ignore) {
        if (single_invitation) {
            ignore->setText(QCoreApplication::translate("Fora.Deck", "Ignore"));
            confirm->setText(QCoreApplication::translate("Fora.Deck", "Add"));
        }
        // Native dialog icons vary by platform and can conflict with the selected theme.
        confirm->setIcon({});
        cancel->setIcon({});
        ignore->setAutoDefault(false);
        confirm->setDefault(true);
        QObject::connect(ignore, &QPushButton::clicked, dialog, [=] {
            service->ignore_discovery_rows(selected_rows());
            dialog->accept();
        });
    }
    QObject::connect(buttons, &QDialogButtonBox::accepted, dialog, [=] {
        service->apply_catalog_preview(selected_rows(), remember->isChecked(),
                                       policy->currentIndex() == 1 ? import_conflict_policy::replace_metadata
                                                                   : import_conflict_policy::skip);
        dialog->accept();
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    QObject::connect(dialog, &QDialog::rejected, service, [=] {
        if (removal)
            service->keep_missing_applications();
        else
            service->cancel_discovery();
    });
    QObject::connect(service, &DesktopService::discovery_changed, dialog, [=] {
        if (!service->is_discovering())
            dialog->reject();
    });
    update_count();
    dialog->ensurePolished();
    const auto row_height =
        qMax(table->verticalHeader()->defaultSectionSize(),
             qMax(icon_size, table->fontMetrics().height()) + appearance::scaled(*context.settings, 16));
    table->verticalHeader()->setDefaultSectionSize(row_height);
    table->verticalHeader()->setMinimumSectionSize(row_height);
    const auto table_frame = table->horizontalHeader()->sizeHint().height() + 2 * table->frameWidth();
    const auto visible_rows = qBound(1, table->rowCount(), 10);
    const auto scrollbar_height = scan ? 0 : table->horizontalScrollBar()->sizeHint().height();
    const auto available = dialog->screen()->availableGeometry().size() - QSize(32, 64);
    const auto width = qMin(appearance::scaled(*context.settings, scan ? 800 : 900), available.width());
    auto content_height = visible_rows * row_height;
    if (scan && table->rowCount() > 0) {
        dialog->resize(width, dialog->height());
        layout->activate();
        table->resizeRowsToContents();
        content_height = 0;
        for (int row = 0; row < visible_rows; ++row)
            content_height += table->rowHeight(row);
        table->verticalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    }
    // Measure the surrounding controls with a content-sized table before allowing manual resizing.
    table->setFixedHeight(table_frame + qMin(content_height, available.height()) + scrollbar_height);
    layout->activate();
    const auto height = layout->hasHeightForWidth() ? layout->totalHeightForWidth(width) : layout->sizeHint().height();
    table->setMaximumHeight(QWIDGETSIZE_MAX);
    table->setMinimumHeight(table_frame + row_height + scrollbar_height);
    dialog->resize(width, qMin(height, available.height()));
    dialog->show();
}

void show_application_tags(const ui_context &context) {
    auto *service = static_cast<DesktopService *>(context.service);
    const auto ids = service->selections();
    if (ids.isEmpty())
        return;
    const auto *settings = context.settings;
    const auto title = QCoreApplication::translate("Fora.Deck", "Tags");
    auto *dialog = new CatalogWriteDialog(context.window);
    dialog->setObjectName("application_tags_dialog");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(title);
    auto *root = new QVBoxLayout(dialog);
    const auto margin = appearance::scaled(*settings, 18);
    root->setContentsMargins(margin, margin, margin, margin);
    root->setSpacing(appearance::scaled(*settings, 10));
    auto *contents = new QWidget;
    contents->setBackgroundRole(QPalette::Base);
    auto *layout = new QVBoxLayout(contents);
    layout->setContentsMargins(0, 0, 0, 2);
    layout->setSpacing(appearance::scaled(*settings, 8));
    auto *heading = new QHBoxLayout;
    auto *icon = new QLabel;
    const auto icon_size = appearance::scaled(*settings, 24);
    icon->setPixmap(appearance::icon("tag", dialog->palette().color(QPalette::Link)).pixmap(icon_size, icon_size));
    heading->addWidget(icon);
    heading->addWidget(label(title, "heading"), 1);
    layout->addLayout(heading);

    const auto *single = ids.size() == 1 ? service->model.find(ids.front()) : nullptr;
    layout->addWidget(label(
        single ? single->name : QCoreApplication::translate("Fora.Deck", "Selected applications: %1").arg(ids.size()),
        "muted"));
    QHash<QString, qsizetype> assignments;
    for (const auto id : ids) {
        if (const auto *record = service->model.find(id)) {
            QSet<QString> keys;
            for (const auto &tag : record->tags)
                keys.insert(tag_name_key(tag));
            for (const auto &key : std::as_const(keys))
                ++assignments[key];
        }
    }

    auto *search = new QLineEdit;
    search->setPlaceholderText(QCoreApplication::translate("Fora.Deck", "Search tags"));
    search->setAccessibleName(search->placeholderText());
    search->setClearButtonEnabled(true);
    layout->addWidget(search);
    auto *tags = new QListWidget;
    tags->setProperty("tag_selector", true);
    tags->setAccessibleName(title);
    tags->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    layout->addWidget(tags);
    const auto add_row = [tags](const QString &tag, const Qt::CheckState state) {
        auto *item = new QListWidgetItem('#' + tag, tags);
        item->setData(Qt::UserRole, tag);
        item->setData(Qt::UserRole + 1, static_cast<int>(state));
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        if (state == Qt::PartiallyChecked)
            item->setFlags(item->flags() | Qt::ItemIsUserTristate);
        item->setCheckState(state);
        return item;
    };
    bool mixed = false;
    QSet<QString> displayed;
    for (const auto &tag : service->catalog().tags) {
        const auto key = tag_name_key(tag);
        if (displayed.contains(key))
            continue;
        displayed.insert(key);
        const auto assigned = assignments.value(key);
        const auto state = assigned == 0 ? Qt::Unchecked : assigned == ids.size() ? Qt::Checked : Qt::PartiallyChecked;
        add_row(tag, state);
        mixed |= state == Qt::PartiallyChecked;
    }
    auto *empty = label({}, "muted");
    layout->addWidget(empty);
    if (mixed)
        layout->addWidget(label(
            QCoreApplication::translate("Fora.Deck", "A dash means the tag is assigned to some selected applications."),
            "caption"));
    auto *new_tags = new QLineEdit;
    new_tags->setPlaceholderText(QCoreApplication::translate("Fora.Deck", "Add tags separated by commas"));
    new_tags->setAccessibleName(new_tags->placeholderText());
    auto *add = button(QCoreApplication::translate("Fora.Deck", "Add"), nullptr, "add");
    add->setAutoDefault(false);
    add->setEnabled(false);
    auto *new_tag_row = new QHBoxLayout;
    new_tag_row->addWidget(new_tags, 1);
    new_tag_row->addWidget(add);
    layout->addLayout(new_tag_row);
    auto *error = label({}, "error");
    layout->addWidget(error);
    error->hide();
    auto *body = scroll(contents);
    root->addWidget(body, 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    auto *save = buttons->button(QDialogButtonBox::Save);
    save->setText(QCoreApplication::translate("Fora.Deck", "Save"));
    save->setProperty("primary", true);
    save->setDefault(true);
    buttons->button(QDialogButtonBox::Cancel)->setText(QCoreApplication::translate("Fora.Deck", "Cancel"));
    root->addWidget(buttons);

    auto *fit_timer = new QTimer(dialog);
    fit_timer->setSingleShot(true);
    const auto request_fit = [fit_timer] { fit_timer->start(0); };
    const auto fit = [=] {
        const auto available = dialog->screen()->availableGeometry().marginsRemoved({12, 12, 12, 12});
        const auto frame_size = dialog->frameGeometry().size() - dialog->size();
        const auto limit = available.size() - frame_size;
        if (limit.isEmpty())
            return;
        const int width = qMin(appearance::scaled(*settings, 468), limit.width());
        const int content_width = qMax(width - 2 * margin, contents->minimumSizeHint().width());
        const auto content_height =
            layout->hasHeightForWidth() ? layout->totalHeightForWidth(content_width) : layout->sizeHint().height();
        const int height = 2 * margin + root->spacing() + content_height + buttons->sizeHint().height();
        dialog->setFixedSize(width, qMin(height, limit.height()));
        if (dialog->isVisible()) {
            const auto frame = dialog->frameGeometry();
            const auto position = QPoint(
                qBound(available.left(), frame.x(), qMax(available.left(), available.right() - frame.width() + 1)),
                qBound(available.top(), frame.y(), qMax(available.top(), available.bottom() - frame.height() + 1)));
            if (position != frame.topLeft())
                dialog->move(dialog->pos() + position - frame.topLeft());
        }
    };
    const auto update_list = [=] {
        const auto query = search->text().trimmed();
        int rows = 0;
        int height = 2 * tags->frameWidth();
        for (int row = 0; row < tags->count(); ++row) {
            const bool visible = tags->item(row)->text().contains(query, Qt::CaseInsensitive);
            tags->item(row)->setHidden(!visible);
            if (!visible)
                continue;
            if (rows < 6)
                height += tags->sizeHintForRow(row);
            ++rows;
        }
        search->setVisible(tags->count() > 5);
        tags->setVisible(rows > 0);
        tags->setFixedHeight(height);
        empty->setText(tags->count() == 0 ? QCoreApplication::translate("Fora.Deck", "No tags")
                                          : QCoreApplication::translate("Fora.Deck", "No matching tags"));
        empty->setVisible(rows == 0);
        request_fit();
    };
    const auto set_error = [=](const QString &text) {
        error->setText(text);
        error->setVisible(!text.isEmpty());
        request_fit();
    };
    const auto stage_tags = [=] {
        if (new_tags->text().trimmed().isEmpty())
            return true;
        QStringList names;
        for (auto tag : new_tags->text().split(',', Qt::SkipEmptyParts)) {
            tag = tag.trimmed();
            if (tag.startsWith('#'))
                tag.remove(0, 1);
            if (!valid_tag_name(tag)) {
                set_error(QCoreApplication::translate("Fora.Deck",
                                                      "Tag: up to 64 characters, without spaces, commas, or #."));
                new_tags->setFocus();
                return false;
            }
            if (!has_tag(names, tag))
                names.append(tag);
        }
        QListWidgetItem *last = nullptr;
        for (const auto &name : names) {
            const auto key = tag_name_key(name);
            QListWidgetItem *existing = nullptr;
            for (int row = 0; row < tags->count(); ++row) {
                auto *item = tags->item(row);
                if (tag_name_key(item->data(Qt::UserRole).toString()) == key) {
                    existing = item;
                    break;
                }
            }
            last = existing ? existing : add_row(name, Qt::Unchecked);
            last->setCheckState(Qt::Checked);
        }
        new_tags->clear();
        search->clear();
        update_list();
        if (last)
            tags->scrollToItem(last);
        return true;
    };
    QObject::connect(search, &QLineEdit::textChanged, dialog, update_list);
    QObject::connect(new_tags, &QLineEdit::textChanged, dialog, [=](const QString &text) {
        add->setEnabled(!text.trimmed().isEmpty());
        set_error({});
    });
    QObject::connect(add, &QPushButton::clicked, dialog, [=] {
        if (stage_tags())
            new_tags->setFocus();
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, dialog, [=] {
        if (dialog->writing || !stage_tags())
            return;
        QStringList add_tags;
        QStringList remove_tags;
        for (int row = 0; row < tags->count(); ++row) {
            const auto *item = tags->item(row);
            if (item->checkState() == item->data(Qt::UserRole + 1).toInt() ||
                item->checkState() == Qt::PartiallyChecked)
                continue;
            (item->checkState() == Qt::Checked ? add_tags : remove_tags).append(item->data(Qt::UserRole).toString());
        }
        if (add_tags.isEmpty() && remove_tags.isEmpty()) {
            dialog->accept();
            return;
        }
        dialog->writing = true;
        contents->setEnabled(false);
        buttons->setEnabled(false);
        set_error({});
        dialog->setProperty("save_request_id",
                            QVariant::fromValue(service->update_metadata(ids, add_tags, remove_tags, -1)));
    });
    QObject::connect(service, &DesktopService::operation_changed, dialog, [=](const operation_result &result) {
        if (result.id != dialog->property("save_request_id").toULongLong() || result.state == operation_state::loading)
            return;
        dialog->setProperty("save_request_id", {});
        dialog->writing = false;
        if (result.state == operation_state::completed)
            dialog->accept();
        else {
            contents->setEnabled(true);
            buttons->setEnabled(true);
            set_error(result.error.user_message);
        }
    });
    QObject::connect(fit_timer, &QTimer::timeout, dialog, fit);
    dialog->ensurePolished();
    tags->ensurePolished();
    update_list();
    fit();
    (tags->count() ? static_cast<QWidget *>(tags) : new_tags)->setFocus();
    dialog->open();
    if (auto *window = dialog->windowHandle())
        QObject::connect(window, &QWindow::screenChanged, dialog, request_fit);
    request_fit();
}
