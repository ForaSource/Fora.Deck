#include <algorithm>
#include <array>
#include <functional>
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QDrag>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QGroupBox>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLineEdit>
#include <QMenu>
#include <QMimeData>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressBar>
#include <QScopedValueRollback>
#include <QScopeGuard>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTabBar>
#include <QTabWidget>
#include <QtConcurrentRun>
#include <QTimer>
#include <QTreeView>
#include <QTreeWidget>
#include <QUrl>
#include <stop_token>

#include "browser_import.h"
#include "DesktopService.h"
#include "editors.h"
#include "LibraryViews.h"
#include "PathHelpers.h"
#include "PluginPresentation.h"
#include "UiHelpers.h"
#include "workspace_automation.h"
#include "WorkspacesView.h"

namespace {
using ui_helpers::button;
using ui_helpers::field;
using ui_helpers::label;
using ui_helpers::prepare_dialog;

QString kind_name(const workspace_item_kind kind) {
    switch (kind) {
    case workspace_item_kind::application:
        return QCoreApplication::translate("Workspaces", "Application");
    case workspace_item_kind::file:
        return QCoreApplication::translate("Workspaces", "File");
    case workspace_item_kind::folder:
        return QCoreApplication::translate("Workspaces", "Folder");
    case workspace_item_kind::url:
        return QCoreApplication::translate("Workspaces", "Link");
    }
    return {};
}

QString add_resource_title(const workspace_item_kind kind) {
    switch (kind) {
    case workspace_item_kind::application:
        return QCoreApplication::translate("Workspaces", "Add application");
    case workspace_item_kind::file:
        return QCoreApplication::translate("Workspaces", "Add file");
    case workspace_item_kind::folder:
        return QCoreApplication::translate("Workspaces", "Add folder");
    case workspace_item_kind::url:
        return QCoreApplication::translate("Workspaces", "Add link");
    }
    return {};
}

QString kind_icon(const workspace_item_kind kind) {
    switch (kind) {
    case workspace_item_kind::application:
        return QStringLiteral("app");
    case workspace_item_kind::file:
        return QStringLiteral("file");
    case workspace_item_kind::folder:
        return QStringLiteral("folder");
    case workspace_item_kind::url:
        return QStringLiteral("external");
    }
    return {};
}

QIcon resource_icon(const workspace_item &item, const LibraryModel &model) {
    if (item.kind == workspace_item_kind::application)
        if (const auto *app = model.find(item.application_id))
            return model.application_icon(*app);
    return appearance::icon(kind_icon(item.kind));
}

QString resource_kind_name(const workspace_item &item) {
    if (item.condition || item.requires_ready)
        return workspace_action_label(item);
    return item.browser_set ? QCoreApplication::translate("Workspaces", "Browser set") : kind_name(item.kind);
}

void setup_table(QTreeWidget *list, const QStringList &headers, const QString &name) {
    list->setProperty("workspace_table", true);
    list->setHeaderLabels(headers);
    list->setAccessibleName(name);
    list->setRootIsDecorated(false);
    list->setSelectionBehavior(QAbstractItemView::SelectRows);
    list->setUniformRowHeights(true);
    list->setAlternatingRowColors(true);
    list->setIconSize({22, 22});
    list->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    for (int column = 1; column < headers.size(); ++column)
        list->header()->setSectionResizeMode(column, QHeaderView::ResizeToContents);
    list->header()->setStretchLastSection(false);
}

QTreeWidget *table(const QStringList &headers, const QString &name) {
    auto *list = new QTreeWidget;
    setup_table(list, headers, name);
    return list;
}

QScrollArea *workspace_panel(QWidget *page) {
    auto *area = ui_helpers::scroll(page);
    area->setFrameShape(QFrame::NoFrame);
    area->setFocusPolicy(Qt::NoFocus);
    const auto reveal = [=](QWidget *current) {
        if (!current || !current->isVisible() || !page->isAncestorOf(current))
            return;
        const auto center = current->mapTo(page, current->rect().center());
        area->ensureVisible(center.x(), center.y(), qMin(current->width() / 2 + 4, area->viewport()->width() / 2),
                            qMin(current->height() / 2 + 4, area->viewport()->height() / 2));
    };
    QObject::connect(qApp, &QApplication::focusChanged, area, [=](QWidget *, QWidget *now) { reveal(now); });
    QObject::connect(
        area->verticalScrollBar(), &QScrollBar::rangeChanged, area, [=] { reveal(QApplication::focusWidget()); },
        Qt::QueuedConnection);
    return area;
}

enum class launch_group { launched, waiting, queued, failed, unverified, cancelled, count };

launch_group launch_status(const workspace_step_report &step) {
    // Placement is independent of launch. A late position check must not subtract an opened resource.
    if (step.browser_tabs_unconfirmed)
        return step.checking_tabs ? launch_group::waiting : launch_group::unverified;
    switch (step.state) {
    case workspace_step_state::pending:
        return launch_group::queued;
    case workspace_step_state::checking:
    case workspace_step_state::launching:
    case workspace_step_state::waiting:
    case workspace_step_state::positioning:
        return launch_group::waiting;
    case workspace_step_state::opened:
    case workspace_step_state::ready:
    case workspace_step_state::reused:
    case workspace_step_state::positioned:
        return step.activation_failed ? launch_group::failed : launch_group::launched;
    case workspace_step_state::skipped:
    case workspace_step_state::failed:
        return launch_group::failed;
    case workspace_step_state::unverified:
        return step.activation_failed ? launch_group::failed : launch_group::unverified;
    case workspace_step_state::cancelled:
        return launch_group::cancelled;
    case workspace_step_state::disabled:
        return launch_group::count;
    }
    return launch_group::count;
}

class LaunchProgress final : public QProgressBar {
    static constexpr auto group_count = static_cast<size_t>(launch_group::count);
    std::array<int, group_count> counts{};
    std::array<QLabel *, group_count> keys{};
    const std::array<QString, group_count> names{QCoreApplication::translate("Workspaces", "Launched"),
                                                 QCoreApplication::translate("Workspaces", "Waiting"),
                                                 QCoreApplication::translate("Workspaces", "Queued"),
                                                 QCoreApplication::translate("Workspaces", "Launch failed"),
                                                 QCoreApplication::translate("Workspaces", "Not verified"),
                                                 QCoreApplication::translate("Workspaces", "Cancelled")};
    int total = 0;

    auto colors() const {
        const auto theme = PluginPresentation::widget_palette(*this);
        const QColor surface(theme.value("surface").toString(palette().color(QPalette::Base).name()));
        const bool dark = surface.lightness() < 128;
        const QColor accent(theme.value("accent").toString(dark ? "#86B6FF" : "#477ACF"));
        return std::array<QColor, group_count>{
            QColor(dark ? "#62CBA2" : "#17845F"), accent,
            QColor(dark ? "#505968" : "#CFD6E0"), QColor(dark ? "#FA858E" : "#C94453"),
            QColor(dark ? "#EDBD62" : "#B47B16"), QColor(dark ? "#9DA6B3" : "#778497")};
    }

    void update_keys() {
        const auto palette = colors();
        QStringList summary;
        for (size_t i = 0; i < keys.size(); ++i) {
            auto *key = keys[i];
            const bool visible = i <= static_cast<size_t>(launch_group::failed) || counts[i] > 0;
            key->setVisible(visible);
            if (!visible)
                continue;
            const auto description = names[i] + ' ' + QString::number(counts[i]);
            key->setAccessibleName(description);
            key->setText(QStringLiteral("<span style='color:%1'>●</span>&nbsp; %2 &nbsp;<b>%3</b>")
                             .arg(palette[i].name(), names[i].toHtmlEscaped(), QString::number(counts[i])));
            summary.append(description);
        }
        setAccessibleDescription(summary.join(", "));
        setToolTip(summary.join('\n'));
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override {
        if (height() <= 0 || width() <= 0)
            return;
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const auto palette = colors();
        if (!total) {
            painter.setBrush(palette[static_cast<size_t>(launch_group::queued)]);
            painter.setPen(Qt::NoPen);
            painter.drawRoundedRect(rect(), height() / 2., height() / 2.);
            return;
        }
        int end = 0;
        for (size_t i = 0; i < counts.size(); ++i) {
            if (!counts[i])
                continue;
            const auto left = qreal(width()) * end / total;
            end += counts[i];
            const auto right = qreal(width()) * end / total;
            const auto gap = qMin(1.5, (right - left) / 6.);
            const QRectF segment(left, 0, right - left, height());
            const auto area = segment.adjusted(left > 0 ? gap : 0, 0, end < total ? -gap : 0, 0);
            const auto radius = qMin(area.height(), area.width()) / 2.;
            QPainterPath path;
            path.addRoundedRect(area, radius, radius);
            painter.fillPath(path, palette[i]);
            if (i == static_cast<size_t>(launch_group::waiting)) {
                painter.save();
                painter.setClipPath(path);
                painter.setPen(QPen(QColor(255, 255, 255, 72), height() / 3.));
                for (auto x = left; x < right + height(); x += height())
                    painter.drawLine(QPointF(x, 0), QPointF(x - height(), height()));
                painter.restore();
            }
        }
    }

public:
    LaunchProgress(DesktopService &service, ui_helpers::AdaptiveToolbar &legend) {
        setObjectName("workspace_progress");
        setProperty("plugin_painted_control", true);
        setAccessibleName(QCoreApplication::translate("Workspaces", "Resources launched"));
        setTextVisible(false);
        for (auto &key : keys) {
            key = label({});
            key->setWordWrap(false);
            key->setTextFormat(Qt::RichText);
            legend.addWidget(key);
        }
        const auto refresh = [this, &service] {
            setFixedHeight(appearance::scaled(service.settings, 12));
            update_keys();
        };
        refresh();
        connect(&service, &DesktopService::appearance_changed, this, refresh, Qt::QueuedConnection);
        if (auto *presentation = service.findChild<PluginPresentation *>())
            connect(presentation, &PluginPresentation::changed, this, refresh, Qt::QueuedConnection);
    }

    void display(const QVector<workspace_step_report> &steps) {
        counts.fill(0);
        total = 0;
        for (const auto &step : steps) {
            const auto group = launch_status(step);
            if (group == launch_group::count)
                continue;
            ++counts[static_cast<size_t>(group)];
            ++total;
        }
        setRange(0, qMax(1, total));
        setValue(counts[static_cast<size_t>(launch_group::launched)]);
        update_keys();
    }

    int enabled_count() const { return total; }
};

class RunReport final : public QTreeWidget {
    std::array<bool, 3> manual_width{};
    bool fitting = false;

    void fit_columns() {
        QScopedValueRollback guard(fitting, true);
        const int available = viewport()->width();
        const int line = fontMetrics().height();
        if (!manual_width[0])
            setColumnWidth(0, qMin(available / 5, 14 * line));
        if (!manual_width[1])
            setColumnWidth(1, qMin(available * 3 / 8, 20 * line));
        if (!manual_width[2])
            setColumnWidth(2, qMax(header()->minimumSectionSize(), available - columnWidth(0) - columnWidth(1)));
    }

protected:
    void resizeEvent(QResizeEvent *event) override {
        QTreeWidget::resizeEvent(event);
        fit_columns();
    }

public:
    RunReport() {
        setup_table(this,
                    {QCoreApplication::translate("Workspaces", "Resource"),
                     QCoreApplication::translate("Workspaces", "Status"),
                     QCoreApplication::translate("Workspaces", "Details")},
                    QCoreApplication::translate("Workspaces", "Workspace run report"));
        setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
        header()->setObjectName("workspace_report_header");
        header()->setSectionResizeMode(QHeaderView::Interactive);
        header()->setMinimumSectionSize(5 * fontMetrics().height());
        connect(header(), &QHeaderView::sectionResized, this, [this](const int column) {
            if (fitting)
                return;
            manual_width[column] = true;
            fit_columns();
        });
    }
};

class ResourceOrder : public QTreeWidget {
public:
    std::function<void(int, int)> reorder;

protected:
    void startDrag(Qt::DropActions) override {
        QDrag drag(this);
        drag.setMimeData(model()->mimeData(selectedIndexes()));
        drag.exec(Qt::MoveAction);
    }

    void dropEvent(QDropEvent *event) override {
        if (event->source() != this || !currentItem())
            return;
        const auto source = indexOfTopLevelItem(currentItem());
        auto *destination = itemAt(event->position().toPoint());
        const auto after = destination && event->position().y() >= visualItemRect(destination).center().y();
        const auto insertion = destination ? indexOfTopLevelItem(destination) + after : topLevelItemCount();
        const auto target = qBound(0, insertion - (source < insertion ? 1 : 0), topLevelItemCount() - 1);
        if (source != target)
            reorder(source, target);
        event->acceptProposedAction();
    }
};

QTreeWidgetItem *row(QTreeWidget *list, const QStringList &values) {
    auto *item = new QTreeWidgetItem(list, values);
    for (int column = 0; column < values.size(); ++column)
        item->setToolTip(column, values[column].toHtmlEscaped());
    return item;
}

QDialogButtonBox *dialog_buttons(QPushButton *primary) {
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    buttons->addButton(primary, QDialogButtonBox::AcceptRole);
    return buttons;
}

class PlacementPreview final : public QWidget {
    QRectF relative;
    QSize screen_size;

public:
    PlacementPreview() {
        setFixedHeight(82);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setAccessibleName(QCoreApplication::translate("Workspaces", "Window preview"));
    }
    void show_layout(const QRectF &rect, const QSize &size) {
        relative = rect;
        screen_size = size;
        update();
    }

protected:
    void paintEvent(QPaintEvent *) override {
        if (screen_size.isEmpty() || width() < 12)
            return;
        QPainter paint(this);
        paint.setRenderHint(QPainter::Antialiasing);
        const auto extent = screen_size.scaled(width() - 8, height() - 10, Qt::KeepAspectRatio);
        const QRectF screen(4, 4, extent.width(), extent.height());
        paint.setPen(QPen(palette().color(QPalette::PlaceholderText), 1.5));
        paint.setBrush(palette().base());
        paint.drawRoundedRect(screen, 5, 5);
        const auto area = screen.adjusted(3, 3, -3, -3);
        const QRectF frame(area.x() + area.width() * relative.x(), area.y() + area.height() * relative.y(),
                           area.width() * relative.width(), area.height() * relative.height());
        auto color = palette().color(QPalette::Link);
        paint.setPen(QPen(color, 1.5));
        color.setAlpha(96);
        paint.setBrush(color);
        paint.drawRoundedRect(frame.intersected(area), 2, 2);
    }
};

class PlacementEditor final : public QGroupBox {
    QComboBox *monitor = new QComboBox;
    QComboBox *positions = new QComboBox;
    QDoubleSpinBox *left;
    QDoubleSpinBox *top;
    QDoubleSpinBox *frame_width;
    QDoubleSpinBox *frame_height;
    std::optional<workspace_placement> original;
    QRectF initial;

    QRectF geometry_fraction() const {
        if (positions->currentData().isValid())
            return positions->currentData().toRectF();
        return QRectF(left->value() / 100, top->value() / 100, frame_width->value() / 100, frame_height->value() / 100);
    }

    bool maximized() const { return positions->currentData(Qt::UserRole + 1).toBool(); }

public:
    PlacementEditor(const workspace_desktop &capabilities, const std::optional<workspace_placement> &saved)
        : QGroupBox(QCoreApplication::translate("Workspaces", "Restore window placement")), original(saved) {
        setObjectName("workspace_placement");
        setCheckable(true);
        setChecked(saved.has_value());
        if (!capabilities.can_place)
            hide();
        setAccessibleName(title());
        auto *body = new QWidget;
        auto *outer = new QVBoxLayout(this);
        outer->addWidget(body);
        auto *form = new QFormLayout(body);
        form->setContentsMargins(0, 0, 0, 0);
        body->setVisible(isChecked());
        connect(this, &QGroupBox::toggled, body, &QWidget::setVisible);
        form->setRowWrapPolicy(QFormLayout::WrapLongRows);
        monitor->addItem(QCoreApplication::translate("Workspaces", "Always use the main screen"), QString{});
        for (const auto &screen : capabilities.monitors)
            monitor->addItem(workspace_monitor_label(screen.id, capabilities.monitors), screen.id);
        const auto geometry = saved ? saved->geometry : QRectF(0.05, 0.05, 0.7, 0.8);
        if (saved) {
            const auto &id = saved->monitor_id;
            if (monitor->findData(id) < 0)
                monitor->addItem(QCoreApplication::translate("Workspaces", "Disconnected screen"), id);
            monitor->setCurrentIndex(monitor->findData(id));
        }
        form->addRow(QCoreApplication::translate("Workspaces", "&Monitor"), monitor);
        form->setRowVisible(monitor, capabilities.monitors.size() > 1 || (saved && !saved->monitor_id.isEmpty()));
        positions->setObjectName("workspace_layout_choice");
        if (saved && !saved->maximized)
            positions->addItem(QCoreApplication::translate("Workspaces", "Saved position"), saved->geometry);
        positions->addItem(QCoreApplication::translate("Workspaces", "Centered"), QRectF(0.15, 0.1, 0.7, 0.8));
        positions->addItem(QCoreApplication::translate("Workspaces", "Left half"), QRectF(0, 0, 0.5, 1));
        positions->addItem(QCoreApplication::translate("Workspaces", "Right half"), QRectF(0.5, 0, 0.5, 1));
        positions->addItem(QCoreApplication::translate("Workspaces", "Maximized"), QRectF(0, 0, 1, 1));
        positions->setItemData(positions->count() - 1, true, Qt::UserRole + 1);
        if (saved && saved->maximized)
            positions->setCurrentIndex(positions->count() - 1);
        positions->addItem(QCoreApplication::translate("Workspaces", "Custom size and position"));
        form->addRow(QCoreApplication::translate("Workspaces", "Window position"), positions);
        auto *diagram = new PlacementPreview;
        form->addRow(QString{}, diagram);
        const auto spin = [&](const QString &caption, const double value, const double minimum) {
            auto *control = new QDoubleSpinBox;
            control->setDecimals(2);
            control->setRange(minimum, 100);
            control->setSuffix(" %");
            control->setValue(value * 100);
            control->setAccessibleName(caption);
            form->addRow(caption, control);
            return control;
        };
        left = spin(QCoreApplication::translate("Workspaces", "Left offset"), geometry.x(), 0);
        top = spin(QCoreApplication::translate("Workspaces", "Top offset"), geometry.y(), 0);
        frame_width = spin(QCoreApplication::translate("Workspaces", "Width"), geometry.width(), 0.01);
        frame_height = spin(QCoreApplication::translate("Workspaces", "Height"), geometry.height(), 0.01);
        initial = geometry_fraction();
        auto *preview = label({}, "muted");
        preview->setTextFormat(Qt::PlainText);
        form->addRow(preview);
        const auto update_preview = [this, form, diagram, preview, monitors = capabilities.monitors] {
            for (auto *spin_box : {left, top, frame_width, frame_height})
                form->setRowVisible(spin_box, !positions->currentData().isValid());
            const auto *screen = workspace_find_monitor(monitor->currentData().toString(), monitors);
            const auto layout = value();
            if (!screen || !layout) {
                preview->clear();
                return;
            }
            diagram->show_layout(layout->geometry, screen->work_area.size());
            const bool invalid = layout->geometry.right() > 1.000001 || layout->geometry.bottom() > 1.000001;
            const bool fallback = !layout->monitor_id.isEmpty() && screen->id != layout->monitor_id;
            preview->setVisible(invalid || fallback);
            preview->setText(invalid
                                 ? QCoreApplication::translate("Workspaces", "The window must fit on the screen.")
                                 : QCoreApplication::translate(
                                       "Workspaces", "The main screen will be used until this screen is reconnected."));
        };
        for (auto *spin_box : {left, top, frame_width, frame_height})
            connect(spin_box, &QDoubleSpinBox::valueChanged, this, update_preview);
        connect(monitor, &QComboBox::currentIndexChanged, this, update_preview);
        connect(positions, &QComboBox::currentIndexChanged, this, update_preview);
        connect(this, &QGroupBox::toggled, this, update_preview);
        update_preview();
    }

    std::optional<workspace_placement> value() const {
        if (!isChecked())
            return {};
        auto frame = geometry_fraction();
        // Do not round a captured layout when only editing the name, profile or monitor.
        if (original && initial == frame && original->maximized == maximized())
            frame = original->geometry;
        return workspace_placement{monitor->currentData().toString(), frame, maximized()};
    }
};

std::optional<workspace_item> edit_item(DesktopService &service, const ui_context &context, QWidget *parent,
                                        const workspace_item &original, const bool editing) {
    QDialog dialog(parent);
    dialog.setWindowTitle(editing ? QCoreApplication::translate("Workspaces", "Edit resource")
                                  : add_resource_title(original.kind));
    prepare_dialog(&dialog, context,
                   original.kind == workspace_item_kind::application ? QSize(640, 580) : QSize(540, 290), {340, 260});
    auto *layout = new QVBoxLayout(&dialog);
    auto *contents = new QWidget;
    auto *form = new QVBoxLayout(contents);
    form->setContentsMargins(0, 0, 0, 0);
    auto *kind = new QComboBox(contents);
    for (const auto option : {workspace_item_kind::application, workspace_item_kind::file, workspace_item_kind::folder,
                              workspace_item_kind::url})
        kind->addItem(appearance::icon(kind_icon(option)), kind_name(option), static_cast<int>(option));
    kind->setCurrentIndex(static_cast<int>(original.kind));
    if (editing)
        field(form, QCoreApplication::translate("Workspaces", "Resource type"), kind);
    else
        kind->hide();

    auto *options = new QStackedWidget;
    form->addWidget(options, 1);
    auto *application_options = new QWidget;
    auto *applications_form = new QVBoxLayout(application_options);
    applications_form->setContentsMargins(0, 0, 0, 0);
    const bool keep_missing = editing && original.kind == workspace_item_kind::application && !original.application_id;
    if (keep_missing)
        applications_form->addWidget(label(
            QCoreApplication::translate("Workspaces", "Missing application · %1").arg(original.display_name), "muted"));
    auto *search = new QLineEdit;
    search->setPlaceholderText(QCoreApplication::translate("Workspaces", "Search library applications…"));
    search->setAccessibleName(search->placeholderText());
    search->setClearButtonEnabled(true);
    applications_form->addWidget(search);
    auto *filter = new LibraryFilter(&dialog);
    filter->setSourceModel(&service.model);
    auto *apps = new QTreeView;
    apps->setModel(filter);
    apps->setRootIsDecorated(false);
    apps->setUniformRowHeights(true);
    apps->setAlternatingRowColors(true);
    apps->setHeaderHidden(true);
    apps->setIconSize({24, 24});
    apps->setAccessibleName(QCoreApplication::translate("Workspaces", "Library applications"));
    apps->setColumnHidden(1, true);
    apps->setColumnHidden(2, true);
    apps->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    const auto app_row = service.model.row_for_id(original.application_id);
    if (app_row >= 0) {
        const auto index = filter->mapFromSource(service.model.index(app_row, 0));
        apps->setCurrentIndex(index);
        apps->scrollTo(index);
    }
    auto *app_empty = label({}, "muted");
    auto *app_results = new QStackedWidget;
    app_results->addWidget(apps);
    app_results->addWidget(app_empty);
    applications_form->addWidget(app_results, 1);
    auto *add_file = button(QCoreApplication::translate("Workspaces", "Add file to library…"), "quiet", "add_app");
    applications_form->addWidget(add_file, 0, Qt::AlignLeft);
    QObject::connect(add_file, &QPushButton::clicked, &dialog, [&] {
        const auto path = QFileDialog::getOpenFileName(&dialog, add_resource_title(workspace_item_kind::application));
        if (path.isEmpty())
            return;
        const auto id = add_application_from_file(service, path, &dialog);
        if (!id)
            return;
        search->clear();
        const auto index = filter->mapFromSource(service.model.index(service.model.row_for_id(id), 0));
        apps->setCurrentIndex(index);
        apps->scrollTo(index);
        apps->setFocus();
    });
    const auto sync_app_results = [&] {
        const bool has_results = filter->rowCount() > 0;
        app_empty->setText(search->text().trimmed().isEmpty()
                               ? QCoreApplication::translate("Workspaces", "Add an application to the library first.")
                               : QCoreApplication::translate("Workspaces", "No applications match your search."));
        app_results->setCurrentWidget(has_results ? static_cast<QWidget *>(apps) : app_empty);
    };
    QObject::connect(filter, &QAbstractItemModel::rowsInserted, &dialog, sync_app_results);
    QObject::connect(filter, &QAbstractItemModel::rowsRemoved, &dialog, sync_app_results);
    QObject::connect(filter, &QAbstractItemModel::modelReset, &dialog, sync_app_results);
    QObject::connect(search, &QLineEdit::textChanged, &dialog, [&](const QString &query) {
        apps->selectionModel()->clear();
        filter->set_query(query);
        sync_app_results();
    });
    sync_app_results();
    const auto app_id = [&] { return apps->currentIndex().data(LibraryModel::id_role).toLongLong(); };

    auto *advanced_button =
        button(QCoreApplication::translate("Workspaces", "Launch and window options"), "quiet", "settings");
    advanced_button->setCheckable(true);
    applications_form->addWidget(advanced_button, 0, Qt::AlignLeft);
    auto *advanced = new QWidget;
    auto *advanced_form = new QVBoxLayout(advanced);
    advanced_form->setContentsMargins(0, 0, 0, 0);
    applications_form->addWidget(advanced);
    advanced->hide();
    QObject::connect(advanced_button, &QPushButton::toggled, advanced, &QWidget::setVisible);
    auto *profile_field = new QWidget;
    auto *profile_form = new QVBoxLayout(profile_field);
    profile_form->setContentsMargins(0, 0, 0, 0);
    auto *profile = new QComboBox;
    field(profile_form, QCoreApplication::translate("Workspaces", "Browser launch profile"), profile);
    advanced_form->addWidget(profile_field);
    auto *reuse =
        new QCheckBox(QCoreApplication::translate("Workspaces", "Reuse existing window when identity is verified"));
    reuse->setChecked(original.reuse_existing);
    advanced_form->addWidget(reuse);

    QHash<qint64, QString> selected_profiles;
    selected_profiles.insert(original.application_id, original.launch_profile);
    QObject::connect(profile, &QComboBox::activated, &dialog,
                     [&](int) { selected_profiles.insert(app_id(), profile->currentData().toString()); });
    const auto load_profiles = [&] {
        const auto id = app_id();
        const auto *found = service.model.find(id);
        const auto selected = selected_profiles.value(id);
        profile->clear();
        profile->addItem(QCoreApplication::translate("Workspaces", "Use application default"), QString{});
        if (found && !Application::launch_modes(*found).isEmpty()) {
            profile->addItem(QCoreApplication::translate("Workspaces", "Use configured launch"), "configured");
            for (const auto &option : service.launch_profiles(*found))
                profile->addItem(option.name, option.id);
        }
        if (id == original.application_id && !selected.isEmpty() && profile->findData(selected) < 0)
            profile->addItem(QCoreApplication::translate("Workspaces", "Unavailable profile · %1").arg(selected),
                             selected);
        profile->setCurrentIndex(qMax(0, profile->findData(selected)));
        profile_field->setVisible(profile->count() > 1);
    };
    QObject::connect(apps->selectionModel(), &QItemSelectionModel::currentChanged, &dialog, load_profiles);
    QObject::connect(filter, &QAbstractItemModel::modelReset, &dialog, load_profiles);
    QObject::connect(&service, &DesktopService::launch_profiles_changed, &dialog, load_profiles);
    load_profiles();

    const auto capabilities = service.workspace_runs().desktop();
    auto *placement = new PlacementEditor(capabilities, original.placement);
    advanced_form->addWidget(placement);
    options->addWidget(application_options);

    auto *target_options = new QWidget;
    auto *target_form = new QVBoxLayout(target_options);
    target_form->setContentsMargins(0, 0, 0, 0);
    auto *target = new QLineEdit(original.target);
    target->setMaxLength(4096);
    auto *target_label = label({}, "muted");
    target_label->setBuddy(target);
    target_form->addWidget(target_label);
    target_form->addWidget(target);
    auto *browse = button(QCoreApplication::translate("Workspaces", "Browse…"), nullptr, "folder");
    target_form->addWidget(browse, 0, Qt::AlignLeft);
    target_form->addStretch();
    options->addWidget(target_options);
    QObject::connect(browse, &QPushButton::clicked, &dialog, [&] {
        const auto selected =
            kind->currentIndex() == static_cast<int>(workspace_item_kind::folder)
                ? QFileDialog::getExistingDirectory(&dialog, kind_name(workspace_item_kind::folder), target->text())
                : QFileDialog::getOpenFileName(&dialog, kind_name(workspace_item_kind::file), target->text());
        if (!selected.isEmpty())
            target->setText(selected);
    });
    const auto show_options = [&] {
        const auto selected_kind = static_cast<workspace_item_kind>(kind->currentData().toInt());
        const bool is_link = selected_kind == workspace_item_kind::url;
        options->setCurrentIndex(selected_kind == workspace_item_kind::application ? 0 : 1);
        const auto caption = is_link ? QCoreApplication::translate("Workspaces", "Web address")
                                     : QCoreApplication::translate("Workspaces", "File or folder path");
        target_label->setText(caption);
        target->setAccessibleName(caption);
        target->setPlaceholderText(is_link ? QStringLiteral("https://") : QString{});
        browse->setVisible(!is_link);
    };
    QObject::connect(kind, &QComboBox::currentIndexChanged, &dialog, show_options);
    show_options();
    layout->addWidget(ui_helpers::scroll(contents), 1);
    auto *error = label({}, "muted");
    error->hide();
    layout->addWidget(error);
    auto *apply = button(editing ? QCoreApplication::translate("Workspaces", "Apply")
                                 : QCoreApplication::translate("Workspaces", "Add to workspace"),
                         "primary", editing ? QStringLiteral("save") : QStringLiteral("add"));
    auto *buttons = dialog_buttons(apply);
    const auto sync_apply = [&] {
        const bool is_app = options->currentIndex() == 0;
        apply->setEnabled(is_app ? app_id() != 0 || keep_missing : !target->text().trimmed().isEmpty());
        error->hide();
    };
    QObject::connect(apps->selectionModel(), &QItemSelectionModel::currentChanged, &dialog, sync_apply);
    QObject::connect(filter, &QAbstractItemModel::modelReset, &dialog, sync_apply);
    QObject::connect(target, &QLineEdit::textChanged, &dialog, sync_apply);
    QObject::connect(options, &QStackedWidget::currentChanged, &dialog, sync_apply);
    QObject::connect(search, &QLineEdit::returnPressed, &dialog, [&] {
        if (filter->rowCount()) {
            apps->setCurrentIndex(filter->index(0, 0));
            apps->setFocus();
        }
    });
    QObject::connect(apps, &QTreeView::activated, &dialog, [&] {
        if (!editing && apply->isEnabled())
            apply->click();
    });
    sync_apply();
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    std::optional<workspace_item> result;
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        workspace_item item;
        item.id = original.id;
        item.condition = original.condition;
        item.requires_ready = original.requires_ready;
        item.kind = static_cast<workspace_item_kind>(kind->currentData().toInt());
        item.enabled = original.enabled;
        if (item.kind == workspace_item_kind::application) {
            item.application_id = app_id();
            if (!item.application_id && !keep_missing)
                return;
            item.display_name = item.application_id ? QString{} : original.display_name;
            item.launch_profile = profile->currentData().toString();
            item.reuse_existing = reuse->isChecked();
            if (capabilities.can_place) {
                item.placement = placement->value();
            } else if (item.application_id == original.application_id) {
                item.placement = original.placement;
            }
        } else {
            item.target = item.kind == workspace_item_kind::url ? target->text().trimmed() : target->text();
        }
        const auto issue = foradeck::workspace_item_issue(item);
        if (!issue.isEmpty()) {
            error->setText(issue);
            error->show();
            if (item.kind != workspace_item_kind::application)
                target->setFocus();
            return;
        }
        result = std::move(item);
        dialog.accept();
    });
    (original.kind == workspace_item_kind::application ? search : target)->setFocus();
    dialog.exec();
    return result;
}

std::optional<workspace_item> edit_browser_set(DesktopService &service, const ui_context &context, QWidget *parent,
                                               workspace_item item) {
    const auto tr = [](const char *text) { return QCoreApplication::translate("BrowserSet", text); };
    QDialog dialog(parent);
    dialog.setObjectName("browser_set_editor");
    dialog.setWindowTitle(item.browser_set ? tr("Edit browser set") : tr("Add browser set"));
    prepare_dialog(&dialog, context, {640, 590}, {370, 415});
    auto *layout = new QVBoxLayout(&dialog);
    auto *form = new QWidget;
    auto *fields = new QVBoxLayout(form);
    fields->setContentsMargins(0, 0, 0, 0);
    auto *browser = new QComboBox;
    browser->setObjectName("browser_set_browser");
    field(fields, tr("Browser"), browser);
    auto *add_browser = button(tr("Add browser to library…"), "quiet", "add_app");
    fields->addWidget(add_browser, 0, Qt::AlignLeft);
    auto *profile = new QComboBox;
    field(fields, tr("Launch profile"), profile);
    auto *mode = new QComboBox;
    mode->addItem(tr("Normal window"), false);
    mode->addItem(tr("Private window"), true);
    mode->setCurrentIndex(item.browser_set && item.browser_set->private_window ? 1 : 0);
    field(fields, tr("Mode"), mode);
    auto *name = new QLineEdit;
    name->setMaxLength(128);
    name->setPlaceholderText(tr("Use the browser name"));
    if (item.browser_set) {
        const auto *record = service.model.find(item.application_id);
        if (!record || record->name != item.display_name)
            name->setText(item.display_name);
    }
    field(fields, tr("Set name (optional)"), name);
    auto *urls = new QPlainTextEdit(item.browser_set ? item.browser_set->urls.join('\n') : QString{});
    urls->setObjectName("browser_set_urls");
    urls->setPlaceholderText(tr("Paste one web address per line in the order you want to open them."));
    urls->setMinimumHeight(110);
    auto *import = button(tr("From browser…"), nullptr, "import");
    auto *links_header = new QHBoxLayout;
    auto *links_label = label(tr("Web links"), "subheading");
    links_label->setBuddy(urls);
    urls->setAccessibleName(links_label->text());
    links_header->addWidget(links_label, 1);
    links_header->addWidget(import);
    fields->addLayout(links_header);
    fields->addWidget(urls, 1);
    const auto capabilities = service.workspace_runs().desktop();
    auto *placement = new PlacementEditor(capabilities, item.placement);
    fields->addWidget(placement);
    layout->addWidget(ui_helpers::scroll(form), 1);
    auto *status = label({}, "muted");
    layout->addWidget(status);
    auto *save = button(item.browser_set ? tr("Apply") : tr("Add to workspace"), "primary", "save");
    auto *buttons = dialog_buttons(save);
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    const auto addresses = [urls] {
        auto links = urls->toPlainText().split('\n', Qt::SkipEmptyParts);
        for (auto &link : links)
            link = link.trimmed();
        links.removeAll(QString{});
        return links;
    };
    const auto selected_browser = [&] { return service.model.find(browser->currentData().toLongLong()); };
    // Desktop entries can include launch options in Exec. Do not reread them on each keystroke.
    QString arguments_issue;
    const auto check_arguments = [&] {
        arguments_issue.clear();
        if (const auto *record = selected_browser()) {
            try {
                Application::validate_workspace_browser_arguments(*record);
            } catch (const std::exception &error) {
                arguments_issue = QString::fromUtf8(error.what());
            }
        }
    };
    const auto refresh_status = [&] {
        const auto *record = selected_browser();
        const auto family = record ? Application::browser_family(*record) : QString{};
        const auto links = addresses();
        const auto private_mode = mode->currentData().toBool();
        const bool is_browser = record && !family.isEmpty();
        const auto limit = family == "firefox" && private_mode ? 1 : foradeck::workspace_browser_url_limit;
        import->setVisible(is_browser);
        import->setEnabled(is_browser && links.size() < limit);
        QString hint;
        if (!is_browser)
            hint = tr("Choose a browser from your library. Add it first if it is missing.");
        else if (limit == 1)
            hint = tr("Firefox can open one link per private browser set.");
        else
            hint = tr("%1 / %2 links · one per line").arg(links.size()).arg(limit);
        if (is_browser && !arguments_issue.isEmpty()) {
            hint = arguments_issue;
            save->setEnabled(false);
        } else if (is_browser && !links.isEmpty() && links.size() <= limit) {
            if (const auto issue = foradeck::workspace_browser_set_issue({private_mode, links}); !issue.isEmpty()) {
                hint = issue;
                save->setEnabled(false);
            } else if (!profile->currentData(Qt::UserRole + 1).toBool()) {
                save->setEnabled(true);
            } else {
                hint = tr("Choose an available browser profile.");
                save->setEnabled(false);
            }
        } else {
            save->setEnabled(false);
        }
        if (save->isEnabled() && capabilities.can_place && placement->isChecked()) {
            auto trial = item;
            trial.placement = placement->value();
            if (const auto issue = foradeck::workspace_item_issue(trial); !issue.isEmpty()) {
                hint = issue;
                save->setEnabled(false);
            }
        }
        status->setText(hint);
    };

    QHash<qint64, QString> profiles{{item.application_id, item.launch_profile}};
    QObject::connect(profile, &QComboBox::activated, &dialog, [&](int) {
        profiles.insert(browser->currentData().toLongLong(), profile->currentData().toString());
        refresh_status();
    });
    const auto refresh_profiles = [&] {
        check_arguments();
        const auto *record = selected_browser();
        const auto selected = profiles.value(browser->currentData().toLongLong());
        profile->clear();
        profile->addItem(tr("Browser default"), QString{});
        if (record) {
            for (const auto &option : service.launch_profiles(*record))
                if (option.kind == "user")
                    profile->addItem(option.name, option.id);
        }
        if (!selected.isEmpty() && profile->findData(selected) < 0) {
            profile->addItem(tr("Unavailable profile · %1").arg(selected.mid(8)), selected);
            profile->setItemData(profile->count() - 1, true, Qt::UserRole + 1);
        }
        profile->setCurrentIndex(qMax(0, profile->findData(selected)));
        profile->setEnabled(record != nullptr);
        refresh_status();
    };
    const auto refresh_browsers = [&](const qint64 selected, const bool allow_default = false) {
        const QSignalBlocker blocked(browser);
        browser->clear();
        browser->addItem(tr("Choose a browser"), 0);
        for (const auto &record : service.catalog().applications)
            if (!Application::browser_family(record).isEmpty())
                browser->addItem(service.model.application_icon(record), record.name, record.id);
        auto browser_index = qMax(0, browser->findData(selected));
        if (!selected && allow_default && browser->count() == 2)
            browser_index = 1;
        browser->setCurrentIndex(browser_index);
        refresh_profiles();
    };
    QObject::connect(browser, &QComboBox::currentIndexChanged, &dialog, refresh_profiles);
    QObject::connect(&service, &DesktopService::launch_profiles_changed, &dialog, refresh_profiles);
    QObject::connect(&service, &DesktopService::catalog_changed, &dialog,
                     [&] { refresh_browsers(browser->currentData().toLongLong()); });
    QObject::connect(mode, &QComboBox::currentIndexChanged, &dialog, refresh_status);
    QObject::connect(placement, &QGroupBox::toggled, &dialog, refresh_status);
    for (auto *spin : placement->findChildren<QDoubleSpinBox *>())
        QObject::connect(spin, &QDoubleSpinBox::valueChanged, &dialog, refresh_status);
    for (auto *choice : placement->findChildren<QComboBox *>())
        QObject::connect(choice, &QComboBox::currentIndexChanged, &dialog, refresh_status);
    QObject::connect(urls, &QPlainTextEdit::textChanged, &dialog, refresh_status);
    QObject::connect(add_browser, &QPushButton::clicked, &dialog, [&] {
        const auto path = QFileDialog::getOpenFileName(&dialog, tr("Choose the browser application"));
        if (!path.isEmpty()) {
            const auto id = add_application_from_file(service, path, &dialog);
            if (id)
                refresh_browsers(id);
        }
    });
    QObject::connect(import, &QPushButton::clicked, &dialog, [&] {
        const auto *record = selected_browser();
        if (!record)
            return;
        const auto browser_snapshot = *record;
        const auto profile_id = profile->currentData().toString();
        const bool profile_available = !profile->currentData(Qt::UserRole + 1).toBool();
        const auto family = Application::browser_family(browser_snapshot);
        const auto limit =
            family == "firefox" && mode->currentData().toBool() ? 1 : foradeck::workspace_browser_url_limit;
        auto links = addresses();
        const auto preview = import_browser_links(context, &dialog, browser_snapshot, limit - links.size(), profile_id);
        if (preview.isEmpty())
            return;
        const auto *current = selected_browser();
        const bool profile_became_unavailable = profile_available && profile->currentData(Qt::UserRole + 1).toBool();
        if (!current || current->id != browser_snapshot.id ||
            current->configuration_id != browser_snapshot.configuration_id || current->path != browser_snapshot.path ||
            profile->currentData().toString() != profile_id || profile_became_unavailable) {
            status->setText(tr("The browser or profile changed. Open the import again."));
            return;
        }
        links.append(preview);
        urls->setPlainText(links.join('\n'));
        urls->moveCursor(QTextCursor::End);
    });
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        check_arguments();
        refresh_status();
        if (save->isEnabled())
            dialog.accept();
    });
    refresh_browsers(item.application_id, !item.browser_set);
    if (dialog.exec() != QDialog::Accepted || !save->isEnabled())
        return std::nullopt;
    const auto *record = selected_browser();
    if (!record)
        return std::nullopt;
    if (capabilities.can_place)
        item.placement = placement->value();
    else if (item.application_id != record->id)
        item.placement.reset();
    item.application_id = record->id;
    item.display_name = name->text().trimmed();
    item.launch_profile = profile->currentData().toString();
    item.reuse_existing = false;
    item.browser_set = workspace_browser_set{mode->currentData().toBool(), addresses()};
    return item;
}

void save_workspace_icon(DesktopService &service, const qint64 id, const library_icon_style &style) {
    const auto key = "appearance/workspaces/" + QString::number(id);
    if (style == library_icon_style{})
        service.settings.remove(key);
    else
        service.settings.setValue(key, QVariantMap{{"icon", style.symbol}, {"hue", style.hue}});
    emit service.workspace_icon_changed(id);
}

bool edit_workspace(DesktopService &service, const ui_context &context, QWidget *parent, workspace_record record,
                    workspace_capture_review *review = nullptr, const qint64 focus_item = 0,
                    const bool begin_recording = false, library_icon_style *draft_icon = nullptr) {
    const bool from_capture = review != nullptr;
    const auto original = record.id ? std::optional{record} : std::nullopt;
    QDialog dialog(parent);
    dialog.setObjectName("workspace_editor");
    dialog.setWindowTitle(record.id ? QCoreApplication::translate("Workspaces", "Edit workspace")
                                    : QCoreApplication::translate("Workspaces", "New workspace"));
    prepare_dialog(&dialog, context, {700, 580}, {390, 440});
    auto *outer = new QVBoxLayout(&dialog);
    auto *form = new QWidget;
    auto *layout = new QVBoxLayout(form);
    layout->setContentsMargins(0, 0, 0, 0);
    auto *name = new QLineEdit(record.name);
    name->setMaxLength(128);
    name->setPlaceholderText(QCoreApplication::translate("Workspaces", "e.g. Design, Study, or Work"));
    const auto caption = QCoreApplication::translate("Workspaces", "Workspace name");
    name->setAccessibleName(caption);
    auto *name_label = label(caption, "muted");
    name_label->setBuddy(name);
    layout->addWidget(name_label);
    auto *identity = new QHBoxLayout;
    auto style = draft_icon ? *draft_icon : library_icon_style::workspace(service.settings, record.id);
    auto *customize = button(QCoreApplication::translate("Fora.Deck", "Icon"));
    customize->setObjectName("workspace_icon");
    customize->setAutoDefault(false);
    customize->setToolTip(QCoreApplication::translate("Workspaces", "Choose an icon and color"));
    const int icon_size = appearance::scaled(service.settings, 22);
    customize->setIconSize({icon_size, icon_size});
    identity->addWidget(customize);
    identity->addWidget(name, 1);
    layout->addLayout(identity);
    layout->addSpacing(8);
    const auto preview_icon = [&] { customize->setIcon(style.icon(*customize)); };
    preview_icon();
    QObject::connect(&service, &DesktopService::appearance_changed, &dialog, preview_icon);
    QObject::connect(customize, &QPushButton::clicked, &dialog, [&] {
        QMenu menu(customize);
        style.add_choices(menu, *customize, true);
        menu.exec(customize->mapToGlobal(QPoint(0, customize->height())));
        preview_icon();
    });

    layout->addWidget(label(QCoreApplication::translate("Workspaces", "Add to workspace"), "subheading"));
    auto *add_actions = new QGridLayout;
    layout->addLayout(add_actions);
    QVector<QPushButton *> add_buttons;
    for (const auto kind : {workspace_item_kind::application, workspace_item_kind::file, workspace_item_kind::folder,
                            workspace_item_kind::url}) {
        const auto position = static_cast<int>(add_buttons.size());
        auto *add = button(kind_name(kind), nullptr, kind_icon(kind));
        add->setAccessibleName(add_resource_title(kind));
        add_actions->addWidget(add, position / 2, position % 2);
        add_buttons.append(add);
    }
    auto *add_set = button(QCoreApplication::translate("Workspaces", "Browser set"), nullptr, "external");
    add_set->setObjectName("add_browser_set");
    add_actions->addWidget(add_set, 2, 0);
    auto *record_actions = button(QCoreApplication::translate("Automation", "Record actions"));
    record_actions->setObjectName("workspace_record_actions");
    add_actions->addWidget(record_actions, 2, 1);
    layout->addSpacing(6);
    auto *resource_hint = label(
        QCoreApplication::translate("Workspaces", "Drag to reorder. Clear a checkbox to skip that resource."), "muted");
    layout->addWidget(resource_hint);
    auto *contents = new QStackedWidget;
    layout->addWidget(contents, 1);
    auto *items = new ResourceOrder;
    setup_table(
        items,
        {QCoreApplication::translate("Workspaces", "Resource"), QCoreApplication::translate("Workspaces", "Type")},
        QCoreApplication::translate("Workspaces", "Resources in launch order"));
    items->setMinimumHeight(appearance::scaled(service.settings, 96));
    items->setDragDropMode(QAbstractItemView::InternalMove);
    items->setDropIndicatorShown(true);
    contents->addWidget(items);
    auto *empty = empty_card(
        QCoreApplication::translate("Workspaces", "Nothing to open yet"),
        QCoreApplication::translate("Workspaces", "Use the buttons above to add your first resource."), "workspaces");
    contents->addWidget(empty);
    auto *actions = new QWidget;
    auto *tools = new QHBoxLayout(actions);
    tools->setContentsMargins(0, 0, 0, 0);
    auto *edit = button(QCoreApplication::translate("Workspaces", "Edit"), nullptr, "edit");
    auto *remove = button(QCoreApplication::translate("Workspaces", "Remove"), nullptr, "trash");
    auto *up = button({}, nullptr, "chevron_up");
    auto *down = button({}, nullptr, "chevron_down");
    up->setAccessibleName(QCoreApplication::translate("Workspaces", "Move up"));
    down->setAccessibleName(QCoreApplication::translate("Workspaces", "Move down"));
    up->setToolTip(up->accessibleName());
    down->setToolTip(down->accessibleName());
    tools->addWidget(edit);
    tools->addWidget(remove);
    tools->addStretch();
    tools->addWidget(up);
    tools->addWidget(down);
    layout->addWidget(actions);
    auto *panel = workspace_panel(form);
    outer->addWidget(panel, 1);
    auto *error = label({}, "muted");
    error->setObjectName("workspace_editor_error");
    error->setTextFormat(Qt::PlainText);
    error->hide();
    outer->addWidget(error);
    auto *save = button(QCoreApplication::translate("Workspaces", "Save workspace"), "primary", "save");
    auto *buttons = dialog_buttons(save);
    auto *trial = button(QCoreApplication::translate("Automation", "Run once"), nullptr, "play");
    trial->setObjectName("workspace_trial");
    buttons->addButton(trial, QDialogButtonBox::ActionRole);
    quint64 trial_id = 0;
    const auto has_rule = [&] {
        return std::ranges::any_of(record.items, [](const auto &item) { return item.condition.has_value(); });
    };
    if (from_capture) {
        auto *back = buttons->button(QDialogButtonBox::Cancel);
        back->setText(QCoreApplication::translate("Workspaces", "Back to windows"));
    }
    outer->addWidget(buttons);
    quint64 save_request = 0;
    const auto selected = [&] { return items->selectionModel()->selectedRows().value(0).row(); };
    const auto sync_buttons = [&] {
        const auto index = selected();
        for (auto *add : add_buttons)
            add->setEnabled(!save_request && record.items.size() < foradeck::workspace_item_limit);
        add_set->setEnabled(!save_request && record.items.size() < foradeck::workspace_item_limit);
        record_actions->setEnabled(!save_request);
        customize->setEnabled(!save_request);
        record_actions->setText(has_rule() ? QCoreApplication::translate("Automation", "Edit recorded actions")
                                           : QCoreApplication::translate("Automation", "Record actions"));
        trial->setVisible(has_rule() && !save_request);
        save->setEnabled(!save_request && !trial_id && !record.items.isEmpty() && !name->text().trimmed().isEmpty());
        edit->setEnabled(!save_request && index >= 0);
        remove->setEnabled(edit->isEnabled());
        up->setEnabled(edit->isEnabled() && index > 0);
        down->setEnabled(edit->isEnabled() && index + 1 < record.items.size());
    };
    const auto refresh_icons = [&] {
        const QSignalBlocker blocked(items);
        for (int index = 0; index < items->topLevelItemCount(); ++index)
            items->topLevelItem(index)->setIcon(0, resource_icon(record.items[index], service.model));
    };
    const auto fill = [&](const int index) {
        const QSignalBlocker blocked(items);
        items->clear();
        for (const auto &item : record.items) {
            auto text = workspace_item_label(item, service.catalog().applications);
            if (item.kind == workspace_item_kind::application && !item.application_id)
                text = QCoreApplication::translate("Workspaces", "Missing application · %1").arg(text);
            auto *entry = row(items, {text, resource_kind_name(item)});
            entry->setCheckState(0, item.enabled ? Qt::Checked : Qt::Unchecked);
            entry->setFlags(entry->flags() | Qt::ItemIsDragEnabled | Qt::ItemIsDropEnabled);
        }
        refresh_icons();
        items->setCurrentItem(items->topLevelItem(index));
        contents->setCurrentWidget(record.items.isEmpty() ? static_cast<QWidget *>(empty) : items);
        actions->setVisible(!record.items.isEmpty());
        resource_hint->setVisible(!record.items.isEmpty());
        error->hide();
        sync_buttons();
    };
    QObject::connect(&service.model, &LibraryModel::icon_ready, &dialog, refresh_icons);
    QObject::connect(name, &QLineEdit::textChanged, &dialog, [&] {
        error->hide();
        sync_buttons();
    });
    QObject::connect(items, &QTreeWidget::itemSelectionChanged, &dialog, sync_buttons);
    QObject::connect(items, &QTreeWidget::itemChanged, &dialog, [&](QTreeWidgetItem *item, int) {
        record.items[items->indexOfTopLevelItem(item)].enabled = item->checkState(0) == Qt::Checked;
    });
    for (int index = 0; index < add_buttons.size(); ++index)
        QObject::connect(add_buttons[index], &QPushButton::clicked, &dialog, [&, index] {
            workspace_item initial;
            initial.kind = static_cast<workspace_item_kind>(index);
            if (auto item = edit_item(service, context, &dialog, initial, false)) {
                item->requires_ready = has_rule();
                record.items.append(std::move(*item));
                if (review)
                    review->origins.append(-1);
                fill(static_cast<int>(record.items.size() - 1));
            }
        });
    QObject::connect(add_set, &QPushButton::clicked, &dialog, [&] {
        if (auto item = edit_browser_set(service, context, &dialog, {})) {
            item->requires_ready = has_rule();
            record.items.append(std::move(*item));
            if (review)
                review->origins.append(-1);
            fill(static_cast<int>(record.items.size() - 1));
        }
    });
    const auto record_client = [&](workspace_record &draft) {
        const auto add = [&](QWidget *owner, const workspace_item_kind kind, const bool browser) {
            if (browser)
                return edit_browser_set(service, context, owner, {});
            workspace_item initial;
            initial.kind = kind;
            return edit_item(service, context, owner, initial, false);
        };
        if (!record_workspace_actions(service, context, &dialog, draft, add))
            return false;
        if (review)
            while (review->origins.size() < draft.items.size())
                review->origins.append(-1);
        return true;
    };
    QObject::connect(record_actions, &QPushButton::clicked, &dialog, [&] {
        if (record_client(record))
            fill(0);
    });
    auto &runs = service.workspace_runs();
    const auto show_trial = [&] {
        if (!trial_id)
            return;
        const bool active = trial_id == runs.run_id() && runs.active();
        form->setEnabled(!active);
        trial->setText(active ? QCoreApplication::translate("Workspaces", "Cancel run")
                              : QCoreApplication::translate("Automation", "Run once"));
        auto text = active ? QCoreApplication::translate("Workspaces", "Opening workspace…")
                           : workspace_outcome_text(runs.outcome());
        for (const auto &step : runs.report()) {
            if (!step.detail.isEmpty() &&
                (step.state == workspace_step_state::checking || step.state == workspace_step_state::failed ||
                 step.state == workspace_step_state::skipped)) {
                text += " · " + step.detail;
                break;
            }
        }
        error->setText(text);
        error->show();
        if (!active)
            trial_id = 0;
        sync_buttons();
    };
    QObject::connect(&runs, &WorkspaceCoordinator::changed, &dialog, show_trial);
    QObject::connect(trial, &QPushButton::clicked, &dialog, [&] {
        if (trial_id) {
            if (trial_id == runs.run_id())
                runs.cancel();
            return;
        }
        auto preview = record;
        preview.id = 0;
        preview.name = name->text().trimmed().isEmpty() ? dialog.windowTitle() : name->text().trimmed();
        const auto issue = foradeck::workspace_record_issue(preview);
        if (issue.isEmpty() && service.is_ready() && !service.profile_busy() && !service.restart_required() &&
            !service.is_scenario_active() && !service.is_discovering())
            trial_id = runs.prepare(std::move(preview), service.catalog().applications);
        if (!trial_id) {
            error->setText(issue.isEmpty()
                               ? QCoreApplication::translate("Workspaces",
                                                             "Finish the current operation before running a workspace.")
                               : issue);
            error->show();
            return;
        }
        show_trial();
    });
    const auto edit_selected = [&] {
        const auto index = selected();
        if (index >= 0 && !save_request)
            if (auto item = record.items[index].browser_set
                                ? edit_browser_set(service, context, &dialog, record.items[index])
                                : edit_item(service, context, &dialog, record.items[index], true)) {
                const auto *app = service.model.find(item->application_id);
                if (item->condition && !item->condition->manual &&
                    (item->application_id != record.items[index].application_id || !app ||
                     workspace_application_key(workspace_executable(*app)) != item->condition->application_key)) {
                    // Closing the recorder must leave the previous client and all of its dependencies intact.
                    const auto timeout = item->condition->timeout_seconds;
                    auto &rule = item->condition.emplace();
                    rule.manual = false;
                    rule.timeout_seconds = timeout;
                    auto draft = record;
                    draft.items[index] = std::move(*item);
                    if (!record_client(draft))
                        return;
                    record = std::move(draft);
                } else {
                    record.items[index] = std::move(*item);
                }
                fill(index);
            }
    };
    QObject::connect(edit, &QPushButton::clicked, &dialog, edit_selected);
    QObject::connect(items, &QTreeWidget::itemActivated, &dialog, edit_selected);
    QObject::connect(remove, &QPushButton::clicked, &dialog, [&] {
        const auto index = selected();
        if (index < 0 || save_request)
            return;
        record.items.removeAt(index);
        if (review)
            review->origins.removeAt(index);
        fill(qMin(index, static_cast<int>(record.items.size()) - 1));
    });
    items->reorder = [&](const int from, const int to) {
        if (!save_request) {
            record.items.move(from, to);
            if (review)
                review->origins.move(from, to);
            fill(to);
        }
    };
    const auto move = [&](const int offset) {
        const auto index = selected();
        if (save_request || index < 0 || index + offset < 0 || index + offset >= record.items.size())
            return;
        record.items.move(index, index + offset);
        if (review)
            review->origins.move(index, index + offset);
        fill(index + offset);
    };
    QObject::connect(up, &QPushButton::clicked, &dialog, [&] { move(-1); });
    QObject::connect(down, &QPushButton::clicked, &dialog, [&] { move(1); });
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        record.name = name->text().trimmed();
        const auto issue = foradeck::workspace_record_issue(record);
        error->setText(issue);
        error->setVisible(!issue.isEmpty());
        if (!issue.isEmpty()) {
            (record.name.isEmpty() ? static_cast<QWidget *>(name) : items)->setFocus();
            return;
        }
        auto expected = original;
        if (original) {
            const auto &workspaces = service.catalog().workspaces;
            const auto current = std::ranges::find(workspaces, original->id, &workspace_record::id);
            if (current == workspaces.cend()) {
                error->setText(QCoreApplication::translate("Workspaces", "The workspace was removed."));
                error->show();
                return;
            }
            if (current->items != original->items ||
                (current->name != original->name && record.name != current->name)) {
                QStringList conflicts;
                if (current->name != original->name)
                    conflicts << QCoreApplication::translate("Workspaces",
                                                             "The workspace was renamed from “%1” to “%2”.")
                                     .arg(original->name, current->name);
                if (current->items != original->items)
                    conflicts << QCoreApplication::translate("Workspaces", "The resource list has changed.");
                else
                    conflicts << QCoreApplication::translate("Workspaces",
                                                             "Use the new name to save your changes to the resources.");
                error->setText(conflicts.join(' '));
                error->show();
                return;
            }
            expected = *current;
        }
        save_request = service.save_workspace(record, std::move(expected));
        if (save_request) {
            buttons->setEnabled(false);
            name->setEnabled(false);
            items->setEnabled(false);
            sync_buttons();
        }
    });
    QObject::connect(&service, &DesktopService::workspace_saved, &dialog, [&](const quint64 request, const qint64 id) {
        if (request == save_request) {
            if (style != library_icon_style::workspace(service.settings, id))
                save_workspace_icon(service, id, style);
            dialog.accept();
        }
    });
    QObject::connect(&service, &DesktopService::operation_changed, &dialog, [&](const operation_result &result) {
        if (save_request && save_request == result.id && result.state == operation_state::error) {
            error->setText(result.error.user_message);
            error->show();
            save_request = 0;
            buttons->setEnabled(true);
            name->setEnabled(true);
            items->setEnabled(true);
            sync_buttons();
        }
    });
    const auto focused = std::ranges::find(std::as_const(record.items), focus_item, &workspace_item::id);
    if (focus_item && focused != record.items.cend()) {
        fill(static_cast<int>(focused - record.items.cbegin()));
        items->setFocus();
    } else {
        fill(0);
        name->setFocus();
    }
    if (auto *presentation = service.findChild<PluginPresentation *>(QString{}, Qt::FindDirectChildrenOnly))
        presentation->apply_region(
            "editors", &dialog,
            {{"body", outer->itemAt(outer->indexOf(panel))}, {"actions", outer->itemAt(outer->indexOf(buttons))}});
    if (begin_recording)
        QTimer::singleShot(0, record_actions, &QPushButton::click);
    const auto accepted = dialog.exec() == QDialog::Accepted;
    if (trial_id && trial_id == runs.run_id())
        runs.cancel();
    if (!accepted && review) {
        if (draft_icon)
            *draft_icon = style;
        record.name = name->text();
        review->draft = std::move(record);
    }
    return accepted;
}

}

void show_workspace_capture(DesktopService &service, const ui_context &context, QWidget *parent,
                            const QVector<workspace_capture_candidate> &candidates) {
    const auto tr = [](const char *text) { return QCoreApplication::translate("Workspaces", text); };
    QDialog dialog(parent);
    dialog.setObjectName("workspace_capture_preview");
    dialog.setWindowTitle(tr("Capture open windows"));
    prepare_dialog(&dialog, context, {760, 460}, {410, 310});
    auto *layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(10);
    layout->addWidget(label(tr("Choose windows and tabs"), "heading"));
    layout->addWidget(label(tr("Choose the windows and tabs to reopen."), "muted"));
    auto *list = table({tr("Window or tab"), tr("Application or site")}, tr("Windows and browser tabs"));
    list->setObjectName("workspace_capture_tree");
    list->setRootIsDecorated(true);
    list->setIndentation(appearance::scaled(service.settings, 22));
    list->header()->setSectionResizeMode(1, QHeaderView::Interactive);
    list->header()->setMinimumSectionSize(appearance::scaled(service.settings, 110));
    list->setAlternatingRowColors(false);
    list->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    list->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    list->setUniformRowHeights(false);
    layout->addWidget(list, 1);
    list->setVisible(!candidates.isEmpty());
    BrowserTabIcons tab_icons(*list);
    if (candidates.isEmpty())
        layout->addWidget(
            empty_card(QCoreApplication::translate("Workspaces", "No eligible windows were found."),
                       QCoreApplication::translate("Workspaces", "You can still build a workspace manually."),
                       "workspaces"),
            1);

    auto *manual_hint =
        label(QCoreApplication::translate("Workspaces",
                                          "Choosing a different library app adds it without the window position."),
              "muted");
    manual_hint->hide();
    layout->addWidget(manual_hint);
    auto *footer = new QHBoxLayout;
    auto *status = label({}, "muted");
    status->setObjectName("workspace_capture_summary");
    footer->addWidget(status, 1);
    auto *next = button({}, "primary", "chevron_right");
    next->setObjectName("workspace_capture_continue");
    auto *buttons = dialog_buttons(next);
    footer->addWidget(buttons);
    layout->addLayout(footer);

    const auto fit_preview = [&] {
        if (candidates.isEmpty())
            return;
        const auto screen = dialog.screen()->availableGeometry();
        const auto available = (screen.size() - QSize(32, 64)).expandedTo({1, 1});
        const auto scaled = [&](const int value) { return appearance::scaled(service.settings, value); };
        int title_width = scaled(200);
        int details_width = scaled(220);
        int controls_width = 0;
        list->doItemsLayout();
        for (auto *item = list->topLevelItem(0); item; item = list->itemBelow(item)) {
            if (item->isFirstColumnSpanned())
                continue;
            const int indentation = list->indentation() * (item->parent() ? 2 : 1);
            // Rows with embedded controls set an explicit height hint with a zero width.
            const int title_hint = list->sizeHintForIndex(list->indexFromItem(item, 0)).width();
            const int title_text = list->fontMetrics().horizontalAdvance(item->text(0));
            const int title_content = qMax(title_hint, title_text + list->iconSize().width() + scaled(24));
            title_width = qMax(title_width, title_content + indentation);
            if (const auto *control = list->itemWidget(item, 1))
                controls_width = qMax(controls_width, control->sizeHint().width());
            else
                details_width = qMax(details_width, list->sizeHintForIndex(list->indexFromItem(item, 1)).width());
        }
        const int scrollbar = list->verticalScrollBar()->sizeHint().width();
        const int horizontal_inset =
            layout->contentsMargins().left() + layout->contentsMargins().right() + 2 * list->frameWidth() + scrollbar;
        const int second_column = qMax(controls_width, qMin(details_width, available.width() / 2));
        list->header()->resizeSection(1, second_column);
        const int width = qBound(qMin(dialog.minimumWidth(), available.width()),
                                 title_width + second_column + horizontal_inset, available.width());
        dialog.resize(width, dialog.height());
        layout->activate();
        list->doItemsLayout();
        int rows_height = 0;
        for (auto *item = list->topLevelItem(0); item && rows_height < available.height(); item = list->itemBelow(item))
            rows_height += list->visualItemRect(item).height();
        const int height = dialog.height() - list->viewport()->height() + rows_height;
        dialog.resize(width, qBound(qMin(dialog.minimumHeight(), available.height()), height, available.height()));
        if (dialog.isVisible()) {
            const auto frame = dialog.frameGeometry();
            dialog.move(qBound(screen.left(), frame.x(), qMax(screen.left(), screen.right() - frame.width() + 1)),
                        qBound(screen.top(), frame.y(), qMax(screen.top(), screen.bottom() - frame.height() + 1)));
        }
    };
    const auto refit = [&] { QTimer::singleShot(0, &dialog, fit_preview); };
    QObject::connect(list, &QTreeWidget::itemExpanded, &dialog, refit);
    QObject::connect(list, &QTreeWidget::itemCollapsed, &dialog, refit);

    QVector<std::optional<workspace_item>> assignments(candidates.size());
    QVector<QComboBox *> choices(candidates.size(), nullptr);
    QVector<workspace_item> selected;
    QVector<int> selected_rows;
    workspace_capture_review review;
    library_icon_style draft_icon;
    struct branch {
        QString family;
        qsizetype snapshot = -1;
        QTreeWidgetItem *controls = nullptr;
        QComboBox *sources = nullptr;
        QCheckBox *without_tabs = nullptr;
        QLabel *hint = nullptr;
        QPushButton *live = nullptr;
        QPushButton *extension = nullptr;
        QHash<qsizetype, QVector<bool>> checked{};
    };
    QVector<branch> branches;
    QSet<QString> families;
    QHash<QString, app_record> browsers;
    for (const auto &candidate : candidates) {
        const auto family = workspace_browser_family(candidate.window);
        branches.append({family});
        if (family.isEmpty())
            continue;
#ifdef FORADECK_ENABLE_BROWSER_EXTENSION
        if (browser_extension_supported(family))
            families.insert(family);
#endif
        app_record browser;
        browser.path = candidate.window.executable;
        browsers.insert(family, browser);
    }
    QVector<browser_capture_window> snapshots;
    QSet<QString> connected;
    QSet<QString> devtools_families;
    bool fetching_saved = !browsers.isEmpty();
    bool fetching_live = !families.isEmpty();

    const auto refresh_selection = [&] {
        const QSignalBlocker block(list);
        selected.clear();
        selected_rows.clear();
        QSet<qint64> used;
        QSet<qsizetype> used_snapshots;
        bool duplicate = false;
        qsizetype tab_count = 0;
        QString issue;
        for (int index = 0; index < list->topLevelItemCount(); ++index) {
            auto item = assignments[index];
            auto *root = list->topLevelItem(index);
            const bool included = item && root->checkState(0) == Qt::Checked;
            const auto *app = included ? service.model.find(item->application_id) : nullptr;
            const bool use_tabs = app && !branches[index].family.isEmpty() && app->arguments.trimmed().isEmpty() &&
                                  Application::browser_family(*app) == branches[index].family;
            QStringList urls;
            for (int child_index = 0; child_index < root->childCount(); ++child_index) {
                auto *child = root->child(child_index);
                const auto url = child->data(0, Qt::UserRole).toString();
                if (url.isEmpty())
                    continue;
                child->setDisabled(!use_tabs);
                if (use_tabs && child->checkState(0) == Qt::Checked)
                    urls.append(url);
            }
            if (!included)
                continue;
            if (use_tabs && !urls.isEmpty()) {
                if (issue.isEmpty())
                    issue = foradeck::workspace_browser_set_issue({false, urls});
                tab_count += urls.size();
                item->browser_set = workspace_browser_set{false, std::move(urls)};
                const auto snapshot = branches[index].snapshot;
                if (snapshot >= 0 && used_snapshots.contains(snapshot))
                    issue = tr("Choose a different tab snapshot for each window.");
                used_snapshots.insert(snapshot);
                const auto profile = snapshot >= 0 ? snapshots[snapshot].profile_id : QString{};
                item->launch_profile = profile.startsWith("profile:") ? profile : QString{};
                item->reuse_existing = false;
            } else if (used.contains(item->application_id)) {
                duplicate = true;
                item->reuse_existing = false;
            }
            used.insert(item->application_id);
            selected.append(std::move(*item));
            selected_rows.append(index);
        }
        const bool over_limit = selected.size() > foradeck::workspace_item_limit;
        next->setEnabled(!over_limit && issue.isEmpty());
        next->setText(selected.isEmpty() ? tr("Create manually") : tr("Review workspace"));
        if (over_limit)
            status->setText(QCoreApplication::translate("Workspaces", "Select up to %1 windows.")
                                .arg(foradeck::workspace_item_limit));
        else if (!issue.isEmpty())
            status->setText(issue);
        else if (duplicate)
            status->setText(tr("Additional windows request a new instance. Review launch options for each project."));
        else
            status->setText(tr("Windows: %1 · Tabs: %2").arg(selected.size()).arg(tab_count));
        status->setVisible(!candidates.isEmpty());
    };
    const auto refresh_icons = [&] {
        const QSignalBlocker blocked(list);
        for (int index = 0; index < list->topLevelItemCount(); ++index) {
            auto *entry = list->topLevelItem(index);
            const auto &candidate = candidates[index];
            if (auto *choice = choices[index])
                for (int option = 0; option < candidate.launch_options.size(); ++option)
                    choice->setItemIcon(option + 1, resource_icon(candidate.launch_options[option], service.model));
            if (const auto &item = assignments[index]) {
                entry->setIcon(0, resource_icon(*item, service.model));
            } else {
                app_record observed;
                observed.path = candidate.window.executable;
                observed.target_kind = QStringLiteral("executable");
                entry->setIcon(0, service.model.application_icon(observed));
            }
        }
    };
    const auto set_assignment = [&](const int index, std::optional<workspace_item> item) {
        {
            const QSignalBlocker blocked(list);
            assignments[index] = std::move(item);
            list->topLevelItem(index)->setData(0, Qt::CheckStateRole,
                                               assignments[index] ? QVariant(Qt::Checked) : QVariant{});
        }
        refresh_selection();
        refresh_icons();
        fit_preview();
    };

    QSet<qint64> preselected;
    for (int index = 0; index < candidates.size(); ++index) {
        const auto &candidate = candidates[index];
        const auto title = candidate.window.title.isEmpty()
                               ? QCoreApplication::translate("Workspaces", "Untitled window")
                               : candidate.window.title;
        auto app = candidate.item ? candidate.item->display_name : candidate.issue;
        if (candidate.item && candidate.item->placement)
            app += " · " + QCoreApplication::translate("Workspaces", "Window layout");
        auto *entry = row(list, {title, app});
        entry->setForeground(1, list->palette().brush(QPalette::PlaceholderText));
        if (!candidate.window.executable.isEmpty())
            entry->setToolTip(0, (title + '\n' + candidate.window.executable).toHtmlEscaped());
        if (candidate.item) {
            assignments[index] = candidate.item;
            const auto id = candidate.item->application_id;
            const bool already_selected = preselected.contains(id);
            const bool checked = !already_selected && preselected.size() < foradeck::workspace_item_limit;
            if (checked)
                preselected.insert(id);
            entry->setCheckState(0, checked ? Qt::Checked : Qt::Unchecked);
            if (already_selected)
                entry->setToolTip(1, QCoreApplication::translate("Workspaces", "Several windows for this application"));
        } else if (!candidate.launch_options.isEmpty()) {
            auto *choice = new QComboBox;
            choices[index] = choice;
            choice->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
            choice->setMinimumContentsLength(10);
            const auto prompt = QCoreApplication::translate("Workspaces", "Choose launch option…");
            choice->addItem(prompt);
            choice->setAccessibleName(prompt + ' ' + title);
            for (const auto &option : candidate.launch_options) {
                auto name = option.display_name;
                if (const auto *record = service.model.find(option.application_id)) {
                    QStringList details;
                    for (const auto &value :
                         {record->arguments, record->default_launch_profile, record->working_directory})
                        if (!value.isEmpty())
                            details.append(value);
                    if (!details.isEmpty())
                        name += " · " + details.join(" · ");
                    choice->addItem(name);
                    choice->setItemData(choice->count() - 1, (name + '\n' + record->path).toHtmlEscaped(),
                                        Qt::ToolTipRole);
                } else {
                    choice->addItem(name);
                }
            }
            entry->setSizeHint(0, {0, choice->sizeHint().height() + 4});
            list->setItemWidget(entry, 1, choice);
            QObject::connect(choice, &QComboBox::currentIndexChanged, &dialog, [&, index](const int option) {
                set_assignment(index,
                               option > 0 ? std::optional(candidates[index].launch_options[option - 1]) : std::nullopt);
            });
        } else {
            manual_hint->show();
            entry->setText(1, {});
            auto *manual = new QWidget;
            auto *manual_layout = new QVBoxLayout(manual);
            manual_layout->setContentsMargins(4, 3, 4, 3);
            auto *reason = label(candidate.issue, "muted");
            manual_layout->addWidget(reason);
            const auto choose_text = QCoreApplication::translate("Workspaces", "Choose application…");
            auto *add_file =
                button(QCoreApplication::translate("Workspaces", "Add file to library…"), nullptr, "add_app");
            add_file->setAutoDefault(false);
            add_file->setAccessibleName(add_file->text() + ' ' + title);
            add_file->setToolTip(candidate.window.executable.toHtmlEscaped());
            manual_layout->addWidget(add_file, 0, Qt::AlignLeft);
            auto *choose = button(choose_text, "quiet", "library");
            choose->setAutoDefault(false);
            choose->setAccessibleName(choose_text + ' ' + title);
            manual_layout->addWidget(choose, 0, Qt::AlignLeft);
            entry->setSizeHint(0, {0, manual->sizeHint().height()});
            list->setItemWidget(entry, 1, manual);
            const auto select_app = [&, index, entry, reason](workspace_item item) {
                auto name = workspace_item_label(item, service.catalog().applications);
                if (item.placement)
                    name += " · " + QCoreApplication::translate("Workspaces", "Window layout");
                reason->setText(name);
                entry->setToolTip(1, name.toHtmlEscaped());
                set_assignment(index, std::move(item));
            };
            QObject::connect(choose, &QPushButton::clicked, &dialog, [&, index, select_app] {
                auto initial = assignments[index].value_or(workspace_item{});
                initial.placement.reset();
                if (auto item = edit_item(service, context, &dialog, initial, false))
                    select_app(std::move(*item));
            });
            QObject::connect(add_file, &QPushButton::clicked, &dialog, [&, index, select_app, add_file] {
                const auto &observed = candidates[index];
                const auto id = add_application_from_file(service, observed.window.executable, &dialog);
                const auto *app = service.model.find(id);
                if (!app)
                    return;
                workspace_item item;
                item.application_id = id;
                if (!observed.window.executable.isEmpty() && Application::target_kind(*app) == "executable" &&
                    normalized_path(app->path) == normalized_path(observed.window.executable)) {
                    item.placement = observed.window_placement;
                    add_file->setEnabled(false);
                }
                select_app(std::move(item));
            });
        }
    }
    QObject::connect(&service.model, &LibraryModel::icon_ready, &dialog, refresh_icons);
    QObject::connect(list, &QTreeWidget::itemChanged, &dialog, refresh_selection);
    QObject::connect(&service, &DesktopService::catalog_changed, &dialog, refresh_selection);

    const auto note = [&](QTreeWidgetItem *root, const QString &text) {
        auto *child = new QTreeWidgetItem(root, {text});
        child->setFirstColumnSpanned(true);
        child->setForeground(0, list->palette().brush(QPalette::PlaceholderText));
        child->setToolTip(0, text.toHtmlEscaped());
        child->setFlags(Qt::ItemIsEnabled);
        return child;
    };
    const auto fill_tabs = [&](const int index, const qsizetype snapshot) {
        const QSignalBlocker block(list);
        auto *root = list->topLevelItem(index);
        const auto *controls = branches[index].controls;
        for (auto child_index = root->childCount() - 1; child_index >= 0; --child_index)
            if (root->child(child_index) != controls)
                delete root->takeChild(child_index);
        if (snapshot < 0)
            return;
        const auto &window = snapshots[snapshot];
        const auto previous = branches[index].checked.value(snapshot);
        QStringList checked;
        bool selection_limited = false;
        int tab_index = 0;
        for (const auto &link : window.links) {
            const auto site = QUrl(link.url).host();
            const auto title = link.title.simplified();
            auto *child = new QTreeWidgetItem(QStringList{title.isEmpty() ? site : title, site});
            // Keep the source and opt-out above the tabs, even for long sessions.
            root->insertChild(++tab_index, child);
            tab_icons.set(*child, link);
            child->setData(0, Qt::UserRole, link.url);
            child->setToolTip(0, (title + '\n' + link.url).toHtmlEscaped());
            child->setToolTip(1, link.url.toHtmlEscaped());
            child->setForeground(1, list->palette().brush(QPalette::PlaceholderText));
            auto trial = checked;
            trial.append(link.url);
            const bool fits = foradeck::workspace_browser_set_issue({false, trial}).isEmpty();
            const bool include = previous.isEmpty() ? fits : previous.value(tab_index - 1);
            child->setCheckState(0, include ? Qt::Checked : Qt::Unchecked);
            if (include)
                checked = std::move(trial);
            selection_limited |= !fits;
        }
        if (window.truncated || selection_limited)
            note(root, tr("Tab limit reached. Choose the links you want to keep."));
        root->setExpanded(true);
    };

    std::function<void(const QString &)> update_branches;
    for (int index = 0; index < branches.size(); ++index) {
        auto &branch = branches[index];
        if (branch.family.isEmpty())
            continue;
        auto *root = list->topLevelItem(index);
        branch.controls = note(root, {});
        auto *content = new QWidget;
        auto *controls = new QVBoxLayout(content);
        controls->setContentsMargins(4, 3, 4, 3);
        controls->setSpacing(4);
        auto *summary = new QHBoxLayout;
        summary->setSpacing(14);
        branch.without_tabs = new QCheckBox(tr("Without tabs"));
        branch.without_tabs->setObjectName("workspace_capture_without_tabs");
        summary->addWidget(branch.without_tabs);
        branch.hint = label({}, "muted");
        branch.hint->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
        summary->addWidget(branch.hint, 1);
        controls->addLayout(summary);
        branch.sources = new QComboBox;
        branch.sources->setObjectName("workspace_capture_browser_window");
        branch.sources->setAccessibleName(tr("Browser tabs for %1").arg(root->text(0)));
        branch.sources->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        branch.sources->setMinimumContentsLength(14);
        controls->addWidget(branch.sources);
        QObject::connect(branch.without_tabs, &QCheckBox::toggled, branch.sources,
                         [sources = branch.sources](bool skip) { sources->setCurrentIndex(skip ? 0 : 1); });
        QObject::connect(branch.sources, &QComboBox::currentIndexChanged, &dialog, [&, index] {
            auto &current = branches[index];
            if (current.snapshot >= 0) {
                auto &saved = current.checked[current.snapshot];
                saved.clear();
                const auto *parent_row = list->topLevelItem(index);
                for (int i = 0; i < parent_row->childCount(); ++i) {
                    const auto *tab = parent_row->child(i);
                    if (!tab->data(0, Qt::UserRole).toString().isEmpty())
                        saved.append(tab->checkState(0) == Qt::Checked);
                }
            }
            current.snapshot = current.sources->currentData().toLongLong();
            fill_tabs(index, current.snapshot);
            refresh_selection();
            fit_preview();
        });
        const auto family = branch.family;
        if (family != "firefox") {
            branch.live = button(tr("Read live tabs"), "quiet", "workspaces");
            branch.live->setAutoDefault(false);
            controls->addWidget(branch.live, 0, Qt::AlignLeft);
            QObject::connect(branch.live, &QPushButton::clicked, content, [&, family] {
                auto windows = import_live_browser_windows(context, &dialog, browsers.value(family));
                if (!windows.isEmpty()) {
                    devtools_families.insert(family);
                    snapshots.append(windows);
                    update_branches(family);
                }
            });
        }
#ifdef FORADECK_ENABLE_BROWSER_EXTENSION
        if (families.contains(family)) {
            branch.extension = button(tr("Use browser extension"), "quiet", "settings");
            branch.extension->setObjectName("connect_capture_browser");
            branch.extension->setAutoDefault(false);
            controls->addWidget(branch.extension, 0, Qt::AlignLeft);
            QObject::connect(branch.extension, &QPushButton::clicked, content,
                             [&, index, content, path = candidates[index].window.executable] {
                                 app_record target;
                                 target.path = path;
                                 auto &current = branches[index];
                                 current.hint->setText(setup_browser_extension(target));
                                 current.controls->setSizeHint(0, {0, content->sizeHint().height()});
                                 fit_preview();
                             });
        }
#endif
        list->setItemWidget(branch.controls, 0, content);
        root->setExpanded(true);
    }

    update_branches = [&](const QString &family) {
        for (int index = 0; index < branches.size(); ++index) {
            auto &branch = branches[index];
            if (!branch.sources || (!family.isEmpty() && branch.family != family))
                continue;
            const auto options = workspace_browser_snapshots(candidates[index].window, snapshots);
            const bool single =
                options.size() == 1 && std::ranges::count(branches, branch.family, &branch::family) == 1;
            const QSignalBlocker block(branch.sources);
            branch.sources->clear();
            branch.sources->addItem(tr("Do not include browser tabs"), qlonglong(-1));
            for (const auto option : options) {
                const auto &window = snapshots[option];
                const auto title = (!window.title.isEmpty() ? window.title : window.active_title).simplified();
                const auto caption = title.isEmpty() ? tr("Untitled window") : title.left(128);
                const auto source = window.source == browser_capture_source::saved_session ? tr("Saved session")
                                    : window.source == browser_capture_source::devtools    ? tr("DevTools")
                                                                                           : tr("Browser extension");
                const auto profile = window.profile_id.startsWith("profile:")
                                         ? QFileInfo(window.profile_id.mid(8)).fileName()
                                         : tr("Unknown profile");
                auto identity = tr("Snapshot %1").arg(option + 1);
                if (window.window_id >= 0)
                    identity += tr(" · Browser window %1").arg(window.window_id);
                const auto details = tr("%1 · %2 · %3 · %4").arg(caption, source, profile, identity);
                if (single) {
                    branch.hint->setText(source + " · " + profile);
                    branch.hint->setToolTip(details.toHtmlEscaped());
                }
                branch.sources->addItem(details, qlonglong(option));
                branch.sources->setItemData(branch.sources->count() - 1, details.toHtmlEscaped(), Qt::ToolTipRole);
            }
            // Snapshot indexes only grow during this dialog. Keep a chosen snapshot and its checked tabs intact.
            if (single && branch.snapshot < 0 && !branch.without_tabs->isChecked()) {
                branch.snapshot = options.front();
                fill_tabs(index, branch.snapshot);
            }
            branch.sources->setCurrentIndex(qMax(0, branch.sources->findData(qlonglong(branch.snapshot))));
            branch.sources->setVisible(!single && !options.isEmpty());
            branch.without_tabs->setVisible(single);
            if (branch.live)
                branch.live->setVisible(!devtools_families.contains(branch.family));
            if (branch.extension)
                branch.extension->setVisible(!connected.contains(branch.family));
            if (!single)
                branch.hint->setToolTip({});
            if (!single && !options.isEmpty())
                branch.hint->setText(tr("Choose which browser window to include."));
            else if (options.isEmpty() && (fetching_saved || (fetching_live && families.contains(branch.family))))
                branch.hint->setText(tr("Looking for browser tabs…"));
            else if (options.isEmpty())
                branch.hint->setText(tr("No readable browser tabs were found."));
            const auto *content = list->itemWidget(branch.controls, 0);
            branch.controls->setSizeHint(0, {0, content->sizeHint().height()});
        }
        refresh_selection();
        fit_preview();
    };
#ifdef FORADECK_ENABLE_BROWSER_EXTENSION
    BrowserCaptureSession tab_session(
        families, [&](const QString &family, QVector<browser_capture_window> windows, const bool limited) {
            connected.insert(family);
            if (limited)
                for (auto &window : windows)
                    window.truncated = true;
            snapshots.append(windows);
            update_branches(family);
        });
    if (tab_session.listening()) {
        QTimer::singleShot(950, &dialog, [&] {
            fetching_live = false;
            update_branches({});
        });
    } else {
        fetching_live = false;
    }
#endif
    std::stop_source saved_stop;
    const auto stop_reading = qScopeGuard([&] { saved_stop.request_stop(); });
    if (fetching_saved) {
        auto *watcher = new QFutureWatcher<QVector<browser_capture_window>>(&dialog);
        QObject::connect(watcher, &QFutureWatcherBase::finished, &dialog, [&, watcher] {
            fetching_saved = false;
            snapshots.append(watcher->result());
            update_branches({});
        });
        watcher->setFuture(QtConcurrent::run([browsers, stop = saved_stop.get_token()] {
            QVector<browser_capture_window> result;
            for (const auto &browser : browsers) {
                if (stop.stop_requested())
                    break;
                result.append(foradeck::saved_browser_windows(browser, {}, stop));
            }
            return result;
        }));
    }
    update_branches({});
    if (list->topLevelItemCount())
        list->setCurrentItem(list->topLevelItem(0));
    refresh_icons();
    refresh_selection();
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        if (!review.merge(selected, selected_rows)) {
            status->setText(
                tr("Keep the recorded client selected. To replace it, remove the check in the editor first."));
            status->show();
            return;
        }
        if (edit_workspace(service, context, &dialog, review.draft, &review, 0, false, &draft_icon)) {
            dialog.accept();
            return;
        }
        {
            const QSignalBlocker blocked(list);
            for (const int index : selected_rows)
                if (review.previous.contains(index) && !review.origins.contains(index))
                    list->topLevelItem(index)->setCheckState(0, Qt::Unchecked);
        }
        refresh_selection();
    });
    refit();
    dialog.exec();
}

QWidget *workspaces_view(const ui_context &context, QWidget *const parent) {
    auto *service = static_cast<DesktopService *>(context.service);
    auto *runs = &service->workspace_runs();
    auto *page = new QWidget(parent);
    page->setObjectName("workspaces_page");
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(10);
    auto *intro = label(
        QCoreApplication::translate("Workspaces", "Open a group of applications, files, folders and links together."),
        "muted");
    layout->addWidget(intro);
    auto *header = new ui_helpers::AdaptiveToolbar;
    auto *create = button(QCoreApplication::translate("Workspaces", "New workspace"), nullptr, "add");
    auto *capture = button(QCoreApplication::translate("Workspaces", "Capture open windows"), "quiet", "workspaces");
    auto *record = button(QCoreApplication::translate("Automation", "Record actions"), "quiet", "activity");
    record->setObjectName("workspace_record");
    header->addWidget(create);
    header->addWidget(capture);
    header->addWidget(record);
    // A launch requested through an existing profile shortcut or CLI must remain cancellable.
    auto *stop_sequence = button(QCoreApplication::translate("Workspaces", "Cancel run"), "quiet", "stop");
    stop_sequence->setObjectName("cancel_sequence");
    header->addWidget(stop_sequence);
    QObject::connect(stop_sequence, &QPushButton::clicked, service, &DesktopService::cancel_scenario);
    layout->addLayout(header);
    auto *limitation = label({}, "muted");
    layout->addWidget(limitation);
    auto *empty = new QWidget;
    auto *options = new QVBoxLayout(empty);
    options->setContentsMargins(0, 0, 0, 0);
    options->setSpacing(12);
    options->addWidget(label(QCoreApplication::translate("Workspaces", "Create your first workspace"), "subheading"));
    const auto starter = [=](QPushButton *action, const QString &hint) {
        auto *choice =
            task_button(service->settings, action->text(), hint, action->property("appearance_icon").toString());
        QObject::connect(choice, &QPushButton::clicked, action, &QPushButton::click);
        options->addWidget(choice);
        return choice;
    };
    auto *manual = starter(create, QCoreApplication::translate(
                                       "Workspaces", "Choose apps, files and links and set the order they open in."));
    auto *windows =
        starter(capture,
                QCoreApplication::translate("Workspaces", "Choose which open windows to save and reuse their layout."));
    auto *automation = starter(
        record, QCoreApplication::translate("Workspaces", "Wait for a connection before opening the next app."));
    layout->addWidget(empty, 1, Qt::AlignTop);
    auto *list = table({QCoreApplication::translate("Workspaces", "Saved workspaces"),
                        QCoreApplication::translate("Workspaces", "Items")},
                       QCoreApplication::translate("Workspaces", "Saved workspaces"));
    const auto minimum_table_height = appearance::scaled(service->settings, 96);
    list->setObjectName("workspace_projects");
    list->setContextMenuPolicy(Qt::CustomContextMenu);
    QObject::connect(list, &QTreeWidget::customContextMenuRequested, list, [=](const QPoint &position) {
        auto *item = list->itemAt(position);
        if (!item || service->profile_busy() || service->restart_required())
            return;
        const auto id = item->data(0, Qt::UserRole).toLongLong();
        const auto original = library_icon_style::workspace(service->settings, id);
        auto style = original;
        QMenu menu(list);
        style.add_choices(menu, *list, true);
        menu.exec(list->viewport()->mapToGlobal(position));
        if (style != original && !service->profile_busy() && !service->restart_required() &&
            std::ranges::find(service->catalog().workspaces, id, &workspace_record::id) !=
                service->catalog().workspaces.cend())
            save_workspace_icon(*service, id, style);
    });
    const auto refresh_project_icons = [=](const qint64 changed) {
        for (int i = 0; i < list->topLevelItemCount(); ++i) {
            auto *item = list->topLevelItem(i);
            const auto id = item->data(0, Qt::UserRole).toLongLong();
            if (!changed || changed == id)
                item->setIcon(0, library_icon_style::workspace(service->settings, id).icon(*list));
        }
    };
    QObject::connect(service, &DesktopService::workspace_icon_changed, list, refresh_project_icons);
    QObject::connect(
        service, &DesktopService::appearance_changed, list, [=] { refresh_project_icons(0); }, Qt::QueuedConnection);
    const auto fit_projects = [=] {
        const int rows = qBound(1, list->topLevelItemCount(), 5);
        const int row_height = qMax(list->sizeHintForRow(0), list->fontMetrics().height() + 10);
        list->setFixedHeight(list->header()->sizeHint().height() + rows * row_height + 2 * list->frameWidth() + 4);
    };
    QObject::connect(service, &DesktopService::appearance_changed, list, fit_projects, Qt::QueuedConnection);
    layout->addWidget(list);
    auto *divider = new QFrame;
    divider->setObjectName("settings_divider");
    divider->setFixedHeight(1);
    layout->addWidget(divider);
    auto *action_panel = new QFrame;
    action_panel->setProperty("card", true);
    auto *selected_layout = new QVBoxLayout(action_panel);
    selected_layout->setContentsMargins(14, 12, 14, 12);
    selected_layout->setSpacing(8);
    auto *workspace_title = label({}, "subheading");
    selected_layout->addWidget(workspace_title);
    auto *actions = new ui_helpers::AdaptiveToolbar;
    selected_layout->addLayout(actions);
    auto *run = button(QCoreApplication::translate("Workspaces", "Run workspace"), "primary", "play");
    run->setObjectName("workspace_run");
    auto *edit = button(QCoreApplication::translate("Workspaces", "Edit"), nullptr, "edit");
    edit->setObjectName("workspace_edit");
    auto *duplicate = button(QCoreApplication::translate("Workspaces", "Duplicate"), "quiet", "copy");
    auto *remove = button(QCoreApplication::translate("Workspaces", "Delete"), "quiet", "trash");
    auto *login = button(QCoreApplication::translate("Automation", "Run at login"), "quiet", "profile");
    login->setObjectName("workspace_login");
    actions->addWidget(run);
    actions->addWidget(edit);
    actions->addWidget(duplicate);
    actions->addWidget(login);
    actions->addWidget(remove);
    layout->addWidget(action_panel);

    auto *tabs = new QTabWidget;
    tabs->setObjectName("workspaces_tabs");
    tabs->tabBar()->setObjectName("workspace_report_tabs");
    layout->addWidget(tabs, 5);
    auto *resources = table(
        {QCoreApplication::translate("Workspaces", "Resource"), QCoreApplication::translate("Workspaces", "Status")},
        QCoreApplication::translate("Workspaces", "Selected workspace resources"));
    resources->setMinimumHeight(minimum_table_height);
    resources->setTextElideMode(Qt::ElideMiddle);
    tabs->addTab(resources, QCoreApplication::translate("Workspaces", "Workspace contents"));
    auto *last_run = new QWidget;
    auto *run_layout = new QVBoxLayout(last_run);
    const auto run_tab = tabs->addTab(last_run, QCoreApplication::translate("Workspaces", "Last run"));
    tabs->setTabToolTip(run_tab, QCoreApplication::translate("Workspaces", "Last run across workspaces"));
    auto *progress_panel = new QFrame;
    progress_panel->setProperty("card", true);
    auto *progress_layout = new QVBoxLayout(progress_panel);
    progress_layout->setContentsMargins(16, 12, 16, 12);
    progress_layout->setSpacing(10);
    auto *progress_header = new QGridLayout;
    progress_header->setColumnStretch(0, 1);
    progress_header->setHorizontalSpacing(12);
    progress_header->setVerticalSpacing(2);
    auto *progress_title = label({}, "application_title");
    progress_title->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    progress_header->addWidget(progress_title, 0, 0);
    auto *progress_status = label({}, "muted");
    progress_status->setObjectName("workspace_progress_status");
    progress_header->addWidget(progress_status, 1, 0);
    auto *percentage = label({}, "heading");
    percentage->setObjectName("workspace_progress_percent");
    percentage->setWordWrap(false);
    progress_header->addWidget(percentage, 0, 1, Qt::AlignRight);
    auto *progress_count = label({}, "muted");
    progress_count->setObjectName("workspace_progress_count");
    progress_count->setWordWrap(false);
    progress_header->addWidget(progress_count, 1, 1, Qt::AlignRight);
    progress_layout->addLayout(progress_header);
    auto *footer = new QHBoxLayout;
    auto *legend = new ui_helpers::AdaptiveToolbar;
    legend->setSpacing(16);
    footer->addLayout(legend, 1);
    auto *cancel = button(QCoreApplication::translate("Workspaces", "Cancel run"), nullptr, "stop");
    cancel->setObjectName("workspace_cancel");
    footer->addWidget(cancel, 0, Qt::AlignVCenter);
    progress_layout->addLayout(footer);
    auto *progress = new LaunchProgress(*service, *legend);
    progress_layout->insertWidget(1, progress);
    run_layout->addWidget(progress_panel);
    auto *report = new RunReport;
    report->setMinimumHeight(minimum_table_height);
    run_layout->addWidget(report, 3);
    auto *details = label({}, "muted");
    details->setObjectName("workspace_step_details");
    details->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    details->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    run_layout->addWidget(details);
    const auto show_details = [=] {
        const auto *selected_row = report->selectedItems().value(0);
        QStringList lines;
        if (selected_row)
            for (int column = 1; column < 3; ++column) {
                const auto value = selected_row->text(column);
                if (!value.isEmpty() &&
                    report->fontMetrics().horizontalAdvance(value) + 24 > report->columnWidth(column))
                    lines.append(value);
            }
        details->setText(lines.join('\n'));
        details->setVisible(!lines.isEmpty());
    };
    QObject::connect(report, &QTreeWidget::itemSelectionChanged, page, show_details);
    QObject::connect(report->header(), &QHeaderView::sectionResized, page, show_details);
    auto *retry = button(QCoreApplication::translate("Workspaces", "Retry resource"), nullptr, "play");
    retry->setObjectName("workspace_retry");
    auto *recheck = button(QCoreApplication::translate("Workspaces", "Verify tabs again"));
    recheck->setObjectName("workspace_recheck");
    auto *place = button(QCoreApplication::translate("Workspaces", "Review window placement…"));
    place->setObjectName("workspace_review_placement");
    auto *repair = button(QCoreApplication::translate("Workspaces", "Edit resource"), nullptr, "edit");
    repair->setObjectName("workspace_repair");
    auto *export_report =
        button(QCoreApplication::translate("Workspaces", "Export run diagnostics…"), nullptr, "export");
    auto *run_actions = new ui_helpers::AdaptiveToolbar;
    run_actions->addWidget(retry);
    run_actions->addWidget(recheck);
    run_actions->addWidget(place);
    run_actions->addWidget(repair);
    run_actions->addWidget(export_report);
    run_layout->addLayout(run_actions);

    const auto selection = [=]() -> qint64 {
        const auto *selected = list->selectedItems().value(0);
        return selected ? selected->data(0, Qt::UserRole).toLongLong() : 0;
    };
    const auto selected = [=]() -> const workspace_record * {
        const auto &workspaces = service->catalog().workspaces;
        const auto found = std::ranges::find(workspaces, selection(), &workspace_record::id);
        return found == workspaces.cend() ? nullptr : &*found;
    };
    const auto report_workspace = [=]() -> const workspace_record * {
        const auto &workspaces = service->catalog().workspaces;
        const auto found = std::ranges::find(workspaces, runs->workspace_id(), &workspace_record::id);
        return found == workspaces.cend() ? nullptr : &*found;
    };
    const auto report_item = [=] {
        const auto *selected_row = report->selectedItems().value(0);
        return selected_row ? selected_row->data(0, Qt::UserRole).toLongLong() : qint64{0};
    };
    const auto sync_controls = [=] {
        const auto locked = !service->is_ready() || service->profile_busy() || service->restart_required();
        const auto busy = runs->active() || runs->capturing() || service->is_scenario_active();
        stop_sequence->setVisible(service->is_scenario_active());
        create->setEnabled(!locked && !busy);
        record->setEnabled(create->isEnabled());
        capture->setEnabled(create->isEnabled() && runs->desktop().can_capture);
        manual->setEnabled(create->isEnabled());
        windows->setEnabled(capture->isEnabled());
        automation->setEnabled(record->isEnabled());
        run->setEnabled(create->isEnabled() && selected());
        edit->setEnabled(run->isEnabled());
        remove->setEnabled(run->isEnabled());
        duplicate->setEnabled(run->isEnabled());
        login->setEnabled(run->isEnabled());
        login->setText(selection() && login_workspace_id(*service) == selection()
                           ? QCoreApplication::translate("Automation", "Stop running at login")
                           : QCoreApplication::translate("Automation", "Run at login"));
        if (!runs->active() && cancel->hasFocus())
            report->setFocus();
        cancel->setVisible(runs->active());
        const auto *workspace = report_workspace();
        const auto item_id = report_item();
        retry->setVisible(workspace && runs->can_retry(*workspace, item_id) &&
                          runs->matches_catalog(service->catalog()));
        retry->setEnabled(!locked && !busy);
        recheck->setVisible(runs->can_recheck_tabs());
        recheck->setEnabled(!locked && !busy);
        place->setVisible(runs->can_review_placement(report->currentIndex().row()) && workspace &&
                          runs->matches_catalog(service->catalog()));
        place->setEnabled(!locked && !busy);
        repair->setVisible(!runs->active() && workspace && item_id &&
                           std::ranges::find(workspace->items, item_id, &workspace_item::id) !=
                               workspace->items.cend());
        repair->setEnabled(!locked && !busy);
        export_report->setVisible(runs->outcome() != workspace_outcome::none);
        export_report->setEnabled(!locked);
        const auto text = runs->capturing() ? QCoreApplication::translate("Workspaces", "Checking open windows…")
                                            : runs->desktop().limitation;
        limitation->setText(text);
        limitation->setVisible(!text.isEmpty());
    };
    const auto show_selected = [=] {
        resources->clear();
        const auto *workspace = selected();
        const auto &apps = service->catalog().applications;
        workspace_title->setText(workspace ? workspace->name : QString{});
        workspace_title->setVisible(workspace != nullptr && !runs->active());
        if (workspace)
            for (const auto &item : workspace->items) {
                auto status =
                    !item.enabled ? QCoreApplication::translate("Workspaces", "Disabled") : resource_kind_name(item);
                if (item.kind == workspace_item_kind::application &&
                    std::ranges::find(apps, item.application_id, &app_record::id) == apps.cend())
                    status = QCoreApplication::translate("Workspaces", "Missing application");
                else if (!foradeck::workspace_item_issue(item).isEmpty())
                    status = QCoreApplication::translate("Workspaces", "Invalid resource");
                else if (item.enabled && item.placement && !item.condition && !item.requires_ready)
                    status = QCoreApplication::translate("Workspaces", "Window layout");
                const auto full = workspace_item_label(item, apps);
                auto name = full;
                if (item.display_name.isEmpty() &&
                    (item.kind == workspace_item_kind::file || item.kind == workspace_item_kind::folder)) {
                    const QFileInfo target(item.target);
                    if (!target.fileName().isEmpty())
                        name = target.fileName() + "  ·  " + QDir::toNativeSeparators(target.path());
                }
                auto *entry = row(resources, {name, status});
                entry->setToolTip(0, full.toHtmlEscaped());
                entry->setIcon(0, resource_icon(item, service->model));
            }
        tabs->setTabEnabled(0, workspace != nullptr);
        if (workspace && runs->report().isEmpty())
            tabs->setCurrentIndex(0);
        sync_controls();
    };
    QObject::connect(&service->model, &LibraryModel::icon_ready, page, [=] {
        if (const auto *workspace = selected())
            for (int index = 0; index < resources->topLevelItemCount(); ++index)
                resources->topLevelItem(index)->setIcon(0, resource_icon(workspace->items[index], service->model));
    });
    const auto sync_panels = [=] {
        const bool has_workspaces = list->topLevelItemCount() > 0;
        const bool has_report = !runs->report().isEmpty();
        for (auto *action : {create, capture, record})
            action->setVisible(has_workspaces || has_report);
        intro->setVisible(!has_workspaces && !has_report);
        empty->setVisible(!has_workspaces && !has_report);
        list->setVisible(has_workspaces);
        divider->setVisible(has_workspaces);
        action_panel->setVisible(has_workspaces && !runs->active());
        workspace_title->setVisible(selected() && !runs->active());
        tabs->setVisible(has_workspaces || has_report);
    };
    const auto reload = [=](const qint64 requested) {
        const QSignalBlocker blocked(list);
        const auto id = requested ? requested : selection();
        list->clear();
        for (const auto &workspace : service->catalog().workspaces) {
            auto *item = row(list, {workspace.name, QString::number(workspace.items.size())});
            item->setData(0, Qt::UserRole, workspace.id);
            if (workspace.id == id)
                list->setCurrentItem(item);
        }
        refresh_project_icons(0);
        if (!list->currentItem())
            list->setCurrentItem(list->topLevelItem(0));
        fit_projects();
        sync_panels();
        show_selected();
    };
    const auto render_run = [=] {
        const auto &steps = runs->report();
        report->setVisible(!steps.isEmpty());
        progress_panel->setVisible(!steps.isEmpty());
        tabs->setTabEnabled(run_tab, !steps.isEmpty());
        sync_panels();
        if (!steps.isEmpty()) {
            if (last_run->property("run_id").toULongLong() != runs->run_id()) {
                last_run->setProperty("run_id", runs->run_id());
                tabs->setCurrentIndex(run_tab);
            }
            progress_title->setText(runs->name());
            if (report->topLevelItemCount() != steps.size()) {
                report->clear();
                for (qsizetype index = 0; index < steps.size(); ++index)
                    row(report, {});
            }
            bool checking_tabs = false;
            bool checking_placement = false;
            bool reviewing_placement = false;
            for (int index = 0; index < steps.size(); ++index) {
                const auto &step = steps[index];
                auto *item = report->topLevelItem(index);
                item->setData(0, Qt::UserRole, step.item_id);
                auto status = workspace_step_text(step.state);
                if (step.reused && step.state == workspace_step_state::positioned)
                    status = workspace_step_text(workspace_step_state::reused) + " · " + status;
                auto detail = step.detail;
                if (step.tabs_observed) {
                    status = QCoreApplication::translate("Workspaces", "Addresses: %1/%2")
                                 .arg(step.confirmed_tabs)
                                 .arg(step.requested_tabs);
                } else if (step.checking_tabs) {
                    status = QCoreApplication::translate("Workspaces", "Checking tabs");
                } else if (step.browser_tabs_unconfirmed) {
                    status = QCoreApplication::translate("Workspaces", "Tabs not verified");
                }
                if (step.checking_tabs) {
                    checking_tabs |= step.browser_tabs_unconfirmed;
                    checking_placement |= !step.browser_tabs_unconfirmed;
                    detail =
                        step.browser_tabs_unconfirmed
                            ? QCoreApplication::translate("Workspaces", "Launch accepted. Checking the requested tabs…")
                            : QCoreApplication::translate("Workspaces",
                                                          "Addresses verified. Checking window placement…");
                }
                reviewing_placement |= step.checking_placement;
                if (step.opened && step.requested_tabs && step.placement_requested)
                    status +=
                        " · " + (step.placement_verified ? workspace_step_text(workspace_step_state::positioned)
                                 : step.checking_placement || (step.checking_tabs && (!step.placement_attempted ||
                                                                                      !step.browser_tabs_unconfirmed))
                                     ? QCoreApplication::translate("Workspaces", "Placement pending")
                                     : QCoreApplication::translate("Workspaces", "Position not verified"));
                const QStringList texts{step.label, status, detail};
                for (int column = 0; column < texts.size(); ++column) {
                    item->setText(column, texts[column]);
                    item->setToolTip(column, texts[column].toHtmlEscaped());
                }
            }
            if (!report->currentItem())
                report->setCurrentItem(report->topLevelItem(0));
            show_details();
            progress->display(steps);
            const int total = progress->enabled_count();
            const int launched = progress->value();
            percentage->setText(total ? QString::number(qRound(100.0 * launched / total)) + '%' : QStringLiteral("—"));
            progress_count->setText(
                QCoreApplication::translate("Workspaces", "%1 of %2 launched").arg(launched).arg(total));
            progress_count->setVisible(total > 0);
            const auto status =
                !total                ? QCoreApplication::translate("Workspaces", "All resources are disabled")
                : reviewing_placement ? QCoreApplication::translate("Workspaces", "Checking the selected window…")
                : checking_tabs       ? QCoreApplication::translate("Workspaces", "Checking tabs")
                : checking_placement
                    ? QCoreApplication::translate("Workspaces", "Addresses verified. Checking window placement…")
                : runs->active() ? QCoreApplication::translate("Workspaces", "Opening workspace…")
                                 : workspace_outcome_text(runs->outcome());
            progress_status->setText(status);
            progress_status->setVisible(!status.isEmpty());
        }
        sync_controls();
    };

    QObject::connect(service, &DesktopService::catalog_changed, page, [=] { reload(0); });
    QObject::connect(service, &DesktopService::workspace_saved, page, [=](quint64, const qint64 id) { reload(id); });
    QObject::connect(service, &DesktopService::workspace_prepared, page, [=](const qint64 id) {
        reload(id);
        tabs->setCurrentIndex(run_tab);
    });
    QObject::connect(service, &DesktopService::profile_state_changed, page, sync_controls);
    QObject::connect(service, &DesktopService::scenario_changed, page, sync_controls);
    QObject::connect(list, &QTreeWidget::itemSelectionChanged, page, show_selected);
    QObject::connect(report, &QTreeWidget::itemSelectionChanged, page, sync_controls);
    QObject::connect(runs, &WorkspaceCoordinator::changed, page, render_run);
    QObject::connect(runs, &WorkspaceCoordinator::capabilities_changed, page, sync_controls);
    QObject::connect(create, &QPushButton::clicked, page, [=] { edit_workspace(*service, context, page, {}); });
    QObject::connect(record, &QPushButton::clicked, page,
                     [=] { edit_workspace(*service, context, page, {}, nullptr, 0, true); });
    QObject::connect(login, &QPushButton::clicked, page, [=] {
        if (const auto id = selection())
            set_login_workspace(*service, page, login_workspace_id(*service) == id ? 0 : id);
        sync_controls();
    });
    QObject::connect(service, &DesktopService::appearance_changed, page, sync_controls);
    QObject::connect(service, &DesktopService::workspace_creation_requested, create, &QPushButton::click);
    QObject::connect(retry, &QPushButton::clicked, page, [=] {
        if (const auto *workspace = report_workspace(); workspace && runs->can_retry(*workspace, report_item()))
            service->prepare_workspace(workspace->id, report_item());
    });
    QObject::connect(recheck, &QPushButton::clicked, page, [=] {
        if (service->is_ready() && !service->profile_busy() && !service->restart_required() &&
            !service->is_scenario_active())
            runs->recheck_tabs();
    });
    QObject::connect(place, &QPushButton::clicked, page, [=] {
        const auto step = report->currentIndex().row();
        const auto id = runs->run_id();
        if (!runs->can_review_placement(step) || !runs->matches_catalog(service->catalog()) ||
            service->is_scenario_active() || service->profile_busy() || service->restart_required())
            return;
        runs->review_placement(
            step, [service, runs, id, owner = QPointer<QWidget>(page)](
                      const workspace_window &window, const QString &monitor, const QRect &, bool maximize) {
                const auto still_valid = [&] {
                    return owner && runs->run_id() == id && runs->active() && service->is_ready() &&
                           !service->profile_busy() && !service->restart_required() && !service->is_scenario_active() &&
                           runs->matches_catalog(service->catalog());
                };
                if (!still_valid())
                    return false;
                const auto destination = workspace_monitor_label(monitor, runs->desktop().monitors);
                const auto message =
                    (maximize ? QCoreApplication::translate("Workspaces", "Move and maximize “%1” on %2?")
                              : QCoreApplication::translate("Workspaces", "Move “%1” to its saved position on %2?"))
                        .arg(window.title, destination) +
                    "\n\n" +
                    QCoreApplication::translate("Workspaces",
                                                "Check that this is the right window. Its tabs will stay as they are.");
                return ui_helpers::confirm(owner, QCoreApplication::translate("Workspaces", "Review window placement"),
                                           message, QCoreApplication::translate("Workspaces", "Move window")) &&
                       still_valid();
            });
    });
    QObject::connect(repair, &QPushButton::clicked, page, [=] {
        if (const auto *workspace = report_workspace())
            edit_workspace(*service, context, page, *workspace, nullptr, report_item());
    });
    QObject::connect(edit, &QPushButton::clicked, page, [=] {
        if (const auto *workspace = selected())
            edit_workspace(*service, context, page, *workspace);
    });
    QObject::connect(duplicate, &QPushButton::clicked, page, [=] {
        if (const auto *workspace = selected()) {
            auto copy = *workspace;
            copy.id = 0;
            copy.name = QCoreApplication::translate("Workspaces", "Copy of %1").arg(copy.name.left(112));
            for (auto &item : copy.items)
                item.id = 0;
            auto style = library_icon_style::workspace(service->settings, workspace->id);
            edit_workspace(*service, context, page, std::move(copy), nullptr, 0, false, &style);
        }
    });
    QObject::connect(remove, &QPushButton::clicked, page, [=] {
        const auto *workspace = selected();
        if (!workspace)
            return;
        const auto id = workspace->id;
        if (ui_helpers::confirm(page, QCoreApplication::translate("Workspaces", "Delete workspace"),
                                QCoreApplication::translate("Workspaces", "Delete “%1”?").arg(workspace->name),
                                QCoreApplication::translate("Workspaces", "Delete")))
            service->remove_workspace(id);
    });
    QObject::connect(run, &QPushButton::clicked, page, [=] { service->prepare_workspace(selection()); });
    QObject::connect(list, &QTreeWidget::itemActivated, page, [=] {
        if (run->isEnabled())
            run->click();
    });
    QObject::connect(runs, &WorkspaceCoordinator::preflight_ready, page, [=](const quint64 id) {
        auto *owner =
            !runs->workspace_id() && QApplication::activeModalWidget() ? QApplication::activeModalWidget() : page;
        if (!confirm_workspace_automation(*service, owner, id)) {
            if (runs->run_id() == id)
                runs->cancel();
            return;
        }
        if (runs->run_id() != id || !runs->awaiting_confirmation())
            return;
        if (!runs->matches_catalog(service->catalog())) {
            runs->cancel();
            service->notify(QCoreApplication::translate("Workspaces",
                                                        "The workspace or launch options changed. Review them again."));
            return;
        }
        // A browser set asks for a fresh launch. Reuse only a unique window, revalidated at dispatch.
        if (!runs->choose_windows_automatically(id)) {
            runs->cancel();
            return;
        }
        if (runs->start(id))
            cancel->setFocus();
    });
    QObject::connect(runs, &WorkspaceCoordinator::readiness_requested, page,
                     [=](const quint64 id, const QString &client, const int seconds) {
                         auto *owner = !runs->workspace_id() && QApplication::activeModalWidget()
                                           ? QApplication::activeModalWidget()
                                           : page;
                         request_workspace_readiness(*service, owner, id, client, seconds);
                     });
    QObject::connect(cancel, &QPushButton::clicked, runs, &WorkspaceCoordinator::cancel);
    QObject::connect(capture, &QPushButton::clicked, page, [=] {
        service->capture_workspace();
        sync_controls();
    });
    QObject::connect(runs, &WorkspaceCoordinator::capture_ready, page, [=](quint64, const auto &candidates) {
        if (runs->desktop().can_capture)
            show_workspace_capture(*service, context, page, candidates);
    });
    QObject::connect(export_report, &QPushButton::clicked, page, [=] {
        const auto path = QFileDialog::getSaveFileName(
            page, QCoreApplication::translate("Workspaces", "Export run diagnostics"), "workspace-run.json",
            QCoreApplication::translate("Workspaces", "JSON files (*.json)"));
        if (!path.isEmpty())
            service->export_workspace_diagnostics(path);
    });
    QObject::connect(service, &DesktopService::navigation_changed, page, [=] {
        if (service->section() == "workspaces") {
            if (runs->active() && runs->workspace_id()) {
                reload(runs->workspace_id());
                tabs->setCurrentIndex(run_tab);
            }
            runs->check_capabilities();
        }
    });
    reload(0);
    render_run();
    if (auto *presentation = service->findChild<PluginPresentation *>(QString{}, Qt::FindDirectChildrenOnly))
        presentation->apply_region("workspaces", page,
                                   {{"list", layout->itemAt(layout->indexOf(list))},
                                    {"actions", layout->itemAt(layout->indexOf(action_panel))},
                                    {"details", layout->itemAt(layout->indexOf(tabs))}});
    return workspace_panel(page);
}
