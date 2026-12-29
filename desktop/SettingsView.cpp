#include <algorithm>
#include <memory>
#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFutureWatcher>
#include <QGridLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QKeySequenceEdit>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QRegularExpressionValidator>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStylePainter>
#include <QSysInfo>
#include <QTabBar>
#include <QtConcurrent/QtConcurrentRun>
#include <QTextEdit>
#include <QTimer>
#include <QTreeWidget>
#include <QUrl>

#include "ApplicationPaths.h"
#include "ContentModels.h"
#include "ContentOcr.h"
#include "DesktopService.h"
#include "file_search_setup.h"
#include "GithubTokenStore.h"
#include "index_activity.h"
#include "IndexStorage.h"
#include "local_models.h"
#include "localization.h"
#include "PlatformIntegration.h"
#include "PluginManager.h"
#include "ProfileSettings.h"
#include "ProfileView.h"
#include "SearchTools.h"
#include "SelectionButton.h"
#include "service_settings.h"
#include "SettingsView.h"
#include "UiHelpers.h"
#include "UpdateChecker.h"

namespace {
using namespace ui_helpers;

QWidget *page(const QString &title) {
    auto *widget = new QWidget;
    settings_layout(widget, title);
    return widget;
}

void setting_field(QVBoxLayout *layout, const QString &name, QWidget *control) {
    auto *caption = label(name);
    caption->setBuddy(control);
    if (control->accessibleName().isEmpty())
        control->setAccessibleName(name);
    caption->setFixedWidth(caption->fontMetrics().horizontalAdvance("M") * 13);
    auto *row = new QFormLayout;
    row->setContentsMargins(0, 0, 0, 0);
    row->setHorizontalSpacing(12);
    row->setVerticalSpacing(6);
    row->setLabelAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    row->setRowWrapPolicy(QFormLayout::WrapLongRows);
    row->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    row->addRow(caption, control);
    layout->addLayout(row);
}

// Keep the native indicator and keyboard interaction while allowing long descriptions to wrap.
class SettingsCheckBox final : public QCheckBox {
protected:
    bool hitButton(const QPoint &point) const override { return rect().contains(point); }

public:
    explicit SettingsCheckBox(const QString &text) {
        setAccessibleName(text);
        auto *caption = label(text);
        caption->setAttribute(Qt::WA_TransparentForMouseEvents);
        auto *row = new QHBoxLayout(this);
        row->setContentsMargins(QCheckBox::sizeHint().width(), 6, 2, 6);
        row->addWidget(caption);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    }
    QSize minimumSizeHint() const override { return layout()->minimumSize().expandedTo(QCheckBox::sizeHint()); }
    QSize sizeHint() const override {
        return layout() ? layout()->sizeHint().expandedTo(QCheckBox::sizeHint()) : QCheckBox::sizeHint();
    }
};

QCheckBox *checkbox(QWidget *const page, QSettings &settings, const QString &key, const QString &text,
                    const bool default_value) {
    auto *control = new SettingsCheckBox(text);
    control->setProperty("setting_key", key);
    control->setChecked(settings.value(key, default_value).toBool());
    page->layout()->addWidget(control);
    return control;
}

QComboBox *choices(QWidget *const page, QSettings &settings, const QString &key, const QString &text,
                   const QList<QPair<QString, QVariant>> &values, const QVariant &default_value) {
    auto *control = new QComboBox;
    control->setProperty("setting_key", key);
    for (const auto &value : values)
        control->addItem(value.first, value.second);
    const auto index = control->findData(settings.value(key, default_value));
    control->setCurrentIndex(qMax(0, index));
    setting_field(static_cast<QVBoxLayout *>(page->layout()), text, control);
    return control;
}

class SettingsSlider final : public QSlider {
    WidgetMotion squeeze{this, 120};

protected:
    void paintEvent(QPaintEvent *event) override {
        const auto scale = squeeze.currentValue().isValid() ? squeeze.currentValue().toReal() : 1.0;
        if (qFuzzyCompare(scale, 1.0)) {
            QSlider::paintEvent(event);
            return;
        }
        QStylePainter painter(this);
        QStyleOptionSlider option;
        initStyleOption(&option);
        const auto handle = style()->subControlRect(QStyle::CC_Slider, &option, QStyle::SC_SliderHandle, this);
        option.subControls = QStyle::SC_SliderGroove | QStyle::SC_SliderTickmarks;
        painter.drawComplexControl(QStyle::CC_Slider, option);
        option.subControls = QStyle::SC_SliderHandle;
        const auto center = QRectF(handle).center();
        painter.translate(center);
        painter.scale(1.0, scale);
        painter.translate(-center);
        painter.drawComplexControl(QStyle::CC_Slider, option);
    }

public:
    SettingsSlider(int low, int high) : QSlider(Qt::Horizontal) {
        setProperty("settings_slider", true);
        setRange(low, high);
        setSingleStep(1);
        setPageStep(1);
        connect(&squeeze, &QVariantAnimation::valueChanged, this, qOverload<>(&QWidget::update));
        const auto animate = [this](qreal target) {
            squeeze.move(squeeze.currentValue().isValid() ? squeeze.currentValue().toReal() : 1.0, target);
        };
        connect(this, &QSlider::sliderPressed, this, [animate] { animate(0.9); });
        connect(this, &QSlider::sliderReleased, this, [animate] { animate(1.0); });
    }
};

QWidget *general(const ui_context &context, QWidget *) {
    auto *widget = page(QCoreApplication::translate("Fora.Deck", "General"));
    auto &settings = *context.settings;
    auto *layout = static_cast<QVBoxLayout *>(widget->layout());
    auto *language = choices(
        widget, settings, "interface/language", QCoreApplication::translate("Fora.Deck", "Interface language"),
        {{QCoreApplication::translate("Fora.Deck", "System language"), "system"}, {"English", "en"}, {"Русский", "ru"}},
        "system");
    auto *restart_hint =
        label(QCoreApplication::translate("Fora.Deck", "Restart Fora.Deck to apply the new language."), "caption");
    restart_hint->setObjectName("language_restart_hint");
    layout->addWidget(restart_hint);
    restart_hint->hide();
    QObject::connect(
        language, &QComboBox::currentIndexChanged, restart_hint,
        [restart_hint, initial = language->currentIndex()](int index) { restart_hint->setVisible(index != initial); });
    const auto group = [layout](const QString &heading) {
        auto *panel = new QFrame;
        panel->setProperty("card", true);
        auto *fields = new QVBoxLayout(panel);
        fields->setContentsMargins(14, 12, 14, 12);
        fields->setSpacing(6);
        fields->addWidget(label(heading, "subheading"));
        layout->addWidget(panel);
        return panel;
    };
    auto *startup = group(QCoreApplication::translate("Fora.Deck", "Startup and closing"));
    choices(startup, settings, "behavior/startup", QCoreApplication::translate("Fora.Deck", "At startup"),
            {{QCoreApplication::translate("Fora.Deck", "Show the library"), "show"},
             {QCoreApplication::translate("Fora.Deck", "Start in the tray"), "tray"}},
            "show");
    checkbox(startup, settings, "behavior/autostart", QCoreApplication::translate("Fora.Deck", "Start at login"),
             false);
    checkbox(startup, settings, "behavior/close_to_tray",
             QCoreApplication::translate("Fora.Deck", "Minimize to tray on close"), true);
    auto *launch = group(QCoreApplication::translate("Fora.Deck", "Launching applications"));
    choices(launch, settings, "behavior/after_launch", QCoreApplication::translate("Fora.Deck", "After launch"),
            {{QCoreApplication::translate("Fora.Deck", "Keep window in background"), "keep"},
             {QCoreApplication::translate("Fora.Deck", "Minimize the window"), "minimize"}},
            "keep");
    choices(launch, settings, "behavior/relaunch", QCoreApplication::translate("Fora.Deck", "Launch again"),
            {{QCoreApplication::translate("Fora.Deck", "Switch to the open window"), "activate"},
             {QCoreApplication::translate("Fora.Deck", "Open a new instance"), "new"}},
            "activate");
    auto *running = group(QCoreApplication::translate("Fora.Deck", "Running applications"));
    checkbox(running, settings, "monitoring/memory", QCoreApplication::translate("Fora.Deck", "Show memory usage"),
             true);
    checkbox(running, settings, "monitoring/cpu", QCoreApplication::translate("Fora.Deck", "Show CPU usage"), true);
    auto *reset = button(QCoreApplication::translate("Fora.Deck", "Reset settings…"), "danger");
    layout->addSpacing(8);
    settings_actions(layout, {action_button(context.actions.value("welcome")), reset});
    QObject::connect(reset, &QPushButton::clicked, widget, [=] {
        auto *service = static_cast<DesktopService *>(context.service);
        if (!confirm(widget, QCoreApplication::translate("Fora.Deck", "Reset settings"),
                     QCoreApplication::translate(
                         "Fora.Deck", "Restore default interface, shortcuts, sources and behavior settings? "
                                      "Applications, tags, workspaces, history and saved credentials will be "
                                      "kept. Fora.Deck will need a restart."),
                     QCoreApplication::translate("Fora.Deck", "Reset")))
            return;
        if (!service->reset_settings())
            return;
        if (confirm(widget, QCoreApplication::translate("Fora.Deck", "Restart Fora.Deck"),
                    QCoreApplication::translate("Fora.Deck", "Settings were reset. Restart Fora.Deck now?"),
                    QCoreApplication::translate("Fora.Deck", "Restart")))
            service->restart_application();
        if (auto *dialog = qobject_cast<QDialog *>(widget->window()))
            dialog->reject();
    });
    layout->addStretch(1);
    return widget;
}

QWidget *appearance_page(const ui_context &context, QWidget *) {
    auto *widget = page(QCoreApplication::translate("Fora.Deck", "Appearance"));
    auto &settings = *context.settings;
    auto *theme = choices(widget, settings, "appearance/theme", QCoreApplication::translate("Fora.Deck", "Theme"),
                          {{QCoreApplication::translate("Fora.Deck", "Dark"), "dark"},
                           {QCoreApplication::translate("Fora.Deck", "Light"), "light"},
                           {QCoreApplication::translate("Fora.Deck", "System"), "system"}},
                          "dark");
    theme->setObjectName("appearance_theme");
    theme->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    theme->setMinimumContentsLength(12);
    if (auto *manager = context.window->findChild<PluginManager *>(QString{}, Qt::FindDirectChildrenOnly)) {
        const int built_in_count = theme->count();
        const auto refresh_themes = [=](const QString &selected) {
            const QSignalBlocker blocker(theme);
            while (theme->count() > built_in_count)
                theme->removeItem(built_in_count);
            for (const auto &[id, name] : manager->available_themes())
                theme->addItem(name, "plugin:" + id);
            if (selected.startsWith("plugin:") && theme->findData(selected) < 0)
                theme->addItem(QCoreApplication::translate("Fora.Deck", "Unavailable theme (%1)").arg(selected.mid(7)),
                               selected);
            theme->setCurrentIndex(qMax(0, theme->findData(selected)));
        };
        const auto selected = manager->selected_theme();
        refresh_themes(selected.isEmpty() ? theme->currentData().toString() : "plugin:" + selected);
        QObject::connect(
            manager, &PluginManager::status_changed, theme, [=] { refresh_themes(theme->currentData().toString()); },
            Qt::QueuedConnection);
    }
    choices(widget, settings, "appearance/text_scale", QCoreApplication::translate("Fora.Deck", "Text size"),
            {{"100%", 100}, {"125%", 125}, {"150%", 150}, {"200%", 200}}, 100);
#ifdef Q_OS_WIN
    checkbox(widget, settings, "appearance/glass",
             QCoreApplication::translate("Fora.Deck", "Use the Windows 11 window backdrop"), false);
#endif
    checkbox(widget, settings, "appearance/animations",
             QCoreApplication::translate("Fora.Deck", "Enable interface animations"), true);
    auto *glass = checkbox(widget, settings, "appearance/search_glass",
                           QCoreApplication::translate("Fora.Deck", "Use a glass background in quick search"), true);
#ifdef Q_OS_WIN
    glass->setToolTip(QCoreApplication::translate("Fora.Deck",
                                                  "Samples a small grid of colors behind quick search when it opens. "
                                                  "The grid stays in memory until you close it."));
#else
    glass->setToolTip(QCoreApplication::translate("Fora.Deck", "Requires desktop blur support."));
#endif
    auto *slider = new SettingsSlider(3, 10);
    slider->setObjectName("overlay_rows");
    slider->setProperty("setting_key", "search/overlay_rows");
    slider->setValue(qBound(slider->minimum(), settings.value("search/overlay_rows", 5).toInt(), slider->maximum()));
    auto *number = label(QString::number(slider->value()));
    number->setAlignment(Qt::AlignCenter);
    number->setWordWrap(false);
    number->setMinimumWidth(number->fontMetrics().horizontalAdvance("10") + appearance::scaled(settings, 12));
    auto *row = new QWidget;
    auto *row_layout = new QHBoxLayout(row);
    row_layout->setContentsMargins(0, 0, 0, 0);
    row_layout->addWidget(slider, 1);
    row_layout->addWidget(number);
    QObject::connect(slider, &QSlider::valueChanged, number,
                     [number](int value) { number->setText(QString::number(value)); });
    const auto caption = QCoreApplication::translate("Fora.Deck", "Visible results in quick search");
    settings_section(static_cast<QVBoxLayout *>(widget->layout()), caption);
    slider->setAccessibleName(caption);
    widget->layout()->addWidget(row);
    static_cast<QVBoxLayout *>(widget->layout())->addStretch();
    return widget;
}

QWidget *hotkeys(const ui_context &context, QWidget *) {
    auto *widget = page(QCoreApplication::translate("Fora.Deck", "Keyboard shortcuts"));
    auto *tabs = new QTabBar;
    tabs->setObjectName("shortcut_tabs");
    tabs->setDrawBase(false);
    tabs->setExpanding(true);
    tabs->setUsesScrollButtons(true);
    tabs->setElideMode(Qt::ElideNone);
    tabs->setFocusPolicy(Qt::StrongFocus);
    auto *pages = new QStackedWidget;
    pages->setObjectName("shortcut_pages");
    auto *transition = new PageTransition(pages);
    widget->layout()->addWidget(tabs);
    static_cast<QVBoxLayout *>(widget->layout())->addWidget(transition, 1);
    struct shortcut_group {
        QString title;
        QList<QStringList> values;
    };
    const QList<shortcut_group> groups{
        {QCoreApplication::translate("Fora.Deck", "Global shortcuts"),
         {{"shortcuts/global", QCoreApplication::translate("Fora.Deck", "Show the library"),
           desktop_platform::default_global_shortcut()},
          {"shortcuts/overlay", QCoreApplication::translate("Fora.Deck", "Quick search"),
           desktop_platform::default_overlay_shortcut()}}},
        {QCoreApplication::translate("Fora.Deck", "Navigation"),
         {{"shortcuts/search", QCoreApplication::translate("Fora.Deck", "Search the library"), "Ctrl+K"},
          {"shortcuts/settings", QCoreApplication::translate("Fora.Deck", "Open settings"), "Ctrl+,"}}},
        {QCoreApplication::translate("Fora.Deck", "Application actions"),
         {{"shortcuts/add", QCoreApplication::translate("Fora.Deck", "Add"), "Ctrl+N"},
          {"shortcuts/launch", QCoreApplication::translate("Fora.Deck", "Launch application"), "Return"},
          {"shortcuts/new_instance", QCoreApplication::translate("Fora.Deck", "New instance"), "Ctrl+Return"},
          {"shortcuts/open_folder", QCoreApplication::translate("Fora.Deck", "Open application folder"), "Alt+Return"},
          {"shortcuts/copy_path", QCoreApplication::translate("Fora.Deck", "Copy path"), "Ctrl+Shift+C"},
          {"shortcuts/remove", QCoreApplication::translate("Fora.Deck", "Remove from library"), "Delete"}}}};
    for (const auto &group : groups) {
        tabs->addTab(group.title);
        auto *contents = new QWidget;
        auto *layout = new QVBoxLayout(contents);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(12);
        for (const auto &value : group.values) {
            auto *control = new QKeySequenceEdit(QKeySequence::fromString(
                context.settings->value(value[0], value[2]).toString(), QKeySequence::PortableText));
            control->setMinimumWidth(appearance::scaled(*context.settings, 192));
            control->setMaximumSequenceLength(1);
            control->setClearButtonEnabled(true);
            control->setProperty("setting_key", value[0]);
            setting_field(layout, value[1], control);
        }
#ifdef Q_OS_LINUX
        if (pages->count() == 0)
            layout->addWidget(
                label(QCoreApplication::translate("Fora.Deck", "If Wayland blocks global shortcuts, bind foradeck and "
                                                               "foradeck --overlay in your system settings."),
                      "caption"));
#endif
        layout->addWidget(
            label(QCoreApplication::translate("Fora.Deck", "Clear a field to disable its shortcut. Esc is reserved."),
                  "caption"));
        layout->addStretch();
        pages->addWidget(contents);
    }
    auto *service = static_cast<DesktopService *>(context.service);
    tabs->addTab(QCoreApplication::translate("Fora.Deck", "Applications"));
    auto *contents = new QWidget;
    auto *layout = new QVBoxLayout(contents);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(12);
    layout->addWidget(label(
        QCoreApplication::translate("Fora.Deck", "Select an item and choose Edit to assign a shortcut."), "muted"));
    auto *targets = new QTreeWidget;
    targets->setRootIsDecorated(false);
    targets->setHeaderLabels({QCoreApplication::translate("Fora.Deck", "Name"),
                              QCoreApplication::translate("Fora.Deck", "Keyboard shortcuts")});
    targets->header()->setStretchLastSection(false);
    targets->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    targets->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    targets->setMinimumHeight(appearance::scaled(*context.settings, 160));
    targets->setUniformRowHeights(true);
    layout->addWidget(targets, 1);
    auto *edit = button(QCoreApplication::translate("Fora.Deck", "Edit"), "quiet");
    layout->addWidget(edit, 0, Qt::AlignRight);
    const auto open_editor = [=] {
        if (!targets->currentItem())
            return;
        const auto id = targets->currentItem()->data(0, Qt::UserRole).toLongLong();
        auto edit_context = context;
        edit_context.window = contents->window();
        if (const auto *record = service->model.find(id)) {
            edit_context.parameters.insert("record", QVariant::fromValue(*record));
            open_dialog("application_editor", edit_context);
        }
    };
    QObject::connect(edit, &QPushButton::clicked, contents, open_editor);
    QObject::connect(targets, &QTreeWidget::itemActivated, contents, [=](QTreeWidgetItem *, int) { open_editor(); });
    QObject::connect(targets, &QTreeWidget::itemSelectionChanged, contents,
                     [=] { edit->setEnabled(targets->currentItem() != nullptr); });
    auto dirty = std::make_shared<bool>(true);
    const auto refresh = [=] {
        if (pages->currentWidget() != contents || !*dirty)
            return;
        *dirty = false;
        const auto selected = targets->currentItem() ? targets->currentItem()->data(0, Qt::UserRole).toLongLong() : 0;
        targets->clear();
        QList<QTreeWidgetItem *> items;
        items.reserve(service->catalog().applications.size());
        QTreeWidgetItem *current = nullptr;
        const auto missing = QCoreApplication::translate("Fora.Deck", "Not assigned");
        for (const auto &record : service->catalog().applications) {
            const auto sequence = service->target_shortcut(false, record.id);
            auto *item = new QTreeWidgetItem(
                QStringList{record.name, sequence.isEmpty() ? missing : sequence.toString(QKeySequence::NativeText)});
            item->setData(0, Qt::UserRole, record.id);
            item->setToolTip(0, QStringLiteral("foradeck --launch-id ") + QString::number(record.id));
            items.append(item);
            if (record.id == selected)
                current = item;
        }
        targets->addTopLevelItems(items);
        if (current)
            targets->setCurrentItem(current);
        edit->setEnabled(targets->currentItem() != nullptr);
    };
    const auto invalidate = [=] {
        *dirty = true;
        refresh();
    };
    QObject::connect(service, &DesktopService::catalog_changed, contents, invalidate);
    QObject::connect(service, &DesktopService::target_shortcuts_changed, contents, invalidate);
    QObject::connect(pages, &QStackedWidget::currentChanged, contents, refresh);
#ifdef Q_OS_LINUX
    layout->addWidget(
        label(QCoreApplication::translate("Fora.Deck", "On Wayland, configure a desktop shortcut for foradeck "
                                                       "--launch-id <id>."),
              "muted"));
#endif
    pages->addWidget(contents);
    QObject::connect(tabs, &QTabBar::currentChanged, pages, &QStackedWidget::setCurrentIndex);
    QObject::connect(pages, &QStackedWidget::currentChanged, tabs, &QTabBar::setCurrentIndex);
    QObject::connect(pages, &QStackedWidget::currentChanged, transition, [transition] { transition->start(); });
    return widget;
}

QListWidget *folder_setting(const ui_context &context, QWidget *widget, const QString &title, const QString &key,
                            bool allow_files);

QWidget *library_settings(const ui_context &context, QWidget *) {
    auto *service = static_cast<DesktopService *>(context.service);
    auto *widget = page(QCoreApplication::translate("Fora.Deck", "Application sources"));
    auto *layout = static_cast<QVBoxLayout *>(widget->layout());
#ifdef Q_OS_WIN
    checkbox(widget, *context.settings, "sources/registry",
             QCoreApplication::translate("Fora.Deck", "Registered Windows applications"), true);
    checkbox(widget, *context.settings, "sources/start_menu",
             QCoreApplication::translate("Fora.Deck", "Start menu shortcuts"), true);
#else
    checkbox(widget, *context.settings, "sources/registry",
             QCoreApplication::translate("Fora.Deck", "Linux system applications"), true);
    checkbox(widget, *context.settings, "sources/start_menu",
             QCoreApplication::translate("Fora.Deck", "Linux user applications"), true);
#endif
    layout->addWidget(label(
        QCoreApplication::translate("Fora.Deck", "Fora.Deck checks these sources at startup and when they change. "
                                                 "Review new applications before adding them to your library."),
        "caption"));
    auto *clear_exclusions = button(QCoreApplication::translate("Fora.Deck", "Reset discovery exclusions"));
    settings_actions(layout, {action_button(context.actions.value("discover")), clear_exclusions});
    QObject::connect(clear_exclusions, &QPushButton::clicked, service, &DesktopService::clear_discovery_exclusions);
    const auto refresh_exclusions = [=] {
        clear_exclusions->setEnabled(!service->profile_busy() && !service->restart_required() &&
                                     !service->is_discovering());
    };
    QObject::connect(service, &DesktopService::profile_state_changed, clear_exclusions, refresh_exclusions);
    QObject::connect(service, &DesktopService::discovery_changed, clear_exclusions, refresh_exclusions);
    refresh_exclusions();
    widget->layout()->addWidget(context.registry->create("discovery_progress", context, widget));
    folder_setting(context, widget, QCoreApplication::translate("Fora.Deck", "Additional shortcut folders"),
                   "discovery/folders", false);
#ifdef Q_OS_WIN
    const auto extension = QStringLiteral(".lnk");
#else
    const auto extension = QStringLiteral(".desktop");
#endif
    layout->addWidget(
        label(QCoreApplication::translate("Fora.Deck", "Only %1 shortcuts directly inside these folders are checked.")
                  .arg(extension),
              "caption"));
    settings_section(layout, QCoreApplication::translate("Fora.Deck", "Library cleanup"));
    checkbox(widget, *context.settings, "sources/confirm_removal",
             QCoreApplication::translate("Fora.Deck", "Ask before removing uninstalled applications from the library"),
             true);
    checkbox(widget, *context.settings, "sources/remove_unavailable_without_icons",
             QCoreApplication::translate("Fora.Deck", "Automatically remove unavailable applications without icons"),
             true);
    layout->addWidget(label(
        QCoreApplication::translate("Fora.Deck", "Cleanup runs during scans. Entries on disconnected drives are kept."),
        "caption"));
    auto *clear = button(QCoreApplication::translate("Fora.Deck", "Clear usage history"));
    settings_actions(layout, {action_button(context.actions.value("library_health")), clear});
    settings_section(layout, QCoreApplication::translate("Fora.Deck", "Library import and export"));
    layout->addWidget(
        label(QCoreApplication::translate(
                  "Fora.Deck",
                  "JSON includes applications, launch options, favorites and tags. Review changes before importing."),
              "caption"));
    auto *import = button(QCoreApplication::translate("Fora.Deck", "Import…"), nullptr, "import");
    auto *export_button = button(QCoreApplication::translate("Fora.Deck", "Export…"), nullptr, "export");
    settings_actions(layout, {import, export_button});
    QObject::connect(import, &QPushButton::clicked, widget, [=] {
        const auto path =
            QFileDialog::getOpenFileName(widget, QCoreApplication::translate("Fora.Deck", "Import library"), {},
                                         QCoreApplication::translate("Fora.Deck", "Fora.Deck catalog (*.json)"));
        if (!path.isEmpty())
            service->import_catalog(path);
    });
    QObject::connect(export_button, &QPushButton::clicked, widget, [=] {
        const auto path = QFileDialog::getSaveFileName(
            widget, QCoreApplication::translate("Fora.Deck", "Export library"), "foradeck.json",
            QCoreApplication::translate("Fora.Deck", "Fora.Deck catalog (*.json)"));
        if (!path.isEmpty())
            service->export_catalog(path);
    });
    QObject::connect(clear, &QPushButton::clicked, widget, [=] {
        if (confirm(widget, QCoreApplication::translate("Fora.Deck", "Usage history"),
                    QCoreApplication::translate("Fora.Deck",
                                                "Clear application and file usage counts and recent launch "
                                                "times? Applications and tags will be kept."),
                    QCoreApplication::translate("Fora.Deck", "Clear")))
            service->clear_history();
    });
    layout->addStretch(1);
    return widget;
}

QWidget *storage_page(const ui_context &context, QWidget *) {
    auto *service = static_cast<DesktopService *>(context.service);
    auto *widget = page(QCoreApplication::translate("Fora.Deck", "Local data"));
    auto *layout = static_cast<QVBoxLayout *>(widget->layout());
    layout->addWidget(
        label(application_paths::portable_mode()
                  ? QCoreApplication::translate(
                        "Fora.Deck",
                        "Portable mode keeps your profile next to Fora.Deck. Keep the data folder when updating.")
                  : QCoreApplication::translate("Fora.Deck", "Your profile is stored locally in your user account. Use "
                                                             "a profile backup to move it to another computer."),
              "muted"));
    auto *folder = button(QCoreApplication::translate("Fora.Deck", "Open profile folder"), nullptr, "folder");
    layout->addWidget(folder, 0, Qt::AlignLeft);
    QObject::connect(folder, &QPushButton::clicked, service, &DesktopService::open_profile_folder);
    const auto add_path = [=](const QString &title, const QString &path) {
        settings_section(layout, title);
        auto *value = new QTextEdit;
        value->setAccessibleName(title);
        value->setReadOnly(true);
        value->setTabChangesFocus(true);
        value->setFrameShape(QFrame::NoFrame);
        value->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        value->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        value->document()->setDocumentMargin(2);
        QObject::connect(value->document()->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged, value,
                         [value](const QSizeF &size) { value->setFixedHeight(qCeil(size.height()) + 2); });
        value->setPlainText(QDir::toNativeSeparators(path));
        layout->addWidget(value);
        return value;
    };
    auto *files = service->files;
    auto *location = add_path(QCoreApplication::translate("Fora.Deck", "Search indexes"), {});
    auto *numbers = new QWidget;
    auto *grid = new QGridLayout(numbers);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(14);
    grid->setVerticalSpacing(4);
    for (int i = 0; i < 3; ++i)
        grid->setColumnStretch(i, 1);
    const QStringList metrics{QCoreApplication::translate("Fora.Deck", "File names"),
                              QCoreApplication::translate("Fora.Deck", "Content"),
                              QCoreApplication::translate("Fora.Deck", "Temporary files"),
                              QCoreApplication::translate("Fora.Deck", "Models"),
                              QCoreApplication::translate("Fora.Deck", "Drive history"),
                              QCoreApplication::translate("Fora.Deck", "Total on disk")};
    QList<QLabel *> values;
    for (int i = 0; i < metrics.size(); ++i) {
        auto *amount = label(QString::fromUtf8("—"), "subheading");
        amount->setAccessibleName(metrics[i]);
        values.append(amount);
        grid->addWidget(label(metrics[i], "caption"), i / 3 * 2, i % 3);
        grid->addWidget(amount, i / 3 * 2 + 1, i % 3);
    }
    layout->addWidget(numbers);
    auto *summary = label({}, "caption");
    summary->setObjectName("search_storage_size");
    layout->addWidget(summary);
    auto *move = button(QCoreApplication::translate("Fora.Deck", "Move indexes…"), nullptr, "folder");
    move->setObjectName("move_search_indexes");
    auto *retry = button(QCoreApplication::translate("Fora.Deck", "Retry"));
    auto *rebuild = button(QCoreApplication::translate("Fora.Deck", "Rebuild in profile"), nullptr, "refresh");
    rebuild->setObjectName("rebuild_search_indexes");
    settings_actions(layout, {move, retry, rebuild});
    const auto refresh = [=] {
        const auto database = files->index_database();
        const auto online = index_storage::available(database);
        auto folder = QFileInfo(database).dir();
        const auto full_path = database.isEmpty() ? QString{} : QDir::toNativeSeparators(folder.absolutePath());
        if (folder.dirName().startsWith(".foradeck-index-"))
            folder = QFileInfo(folder.absolutePath()).dir();
        location->setPlainText(database.isEmpty() ? QString{} : QDir::toNativeSeparators(folder.absolutePath()));
        location->setToolTip(full_path.toHtmlEscaped());
        const auto editable = !service->profile_busy() && !service->restart_required();
        numbers->setVisible(online && !files->moving_indexes());
        retry->setVisible(!online);
        retry->setEnabled(editable);
        rebuild->setVisible(!online);
        rebuild->setEnabled(editable);
        move->setVisible(online);
        move->setEnabled(!service->profile_busy() && !service->restart_required());
        if (!online || files->moving_indexes()) {
            summary->setText(
                files->moving_indexes()
                    ? QCoreApplication::translate("FileManager", "Moving search indexes…")
                    : QCoreApplication::translate(
                          "Fora.Deck", "Reconnect the drive and choose Retry, or rebuild the indexes here."));
            return;
        }
        auto *measure = new QFutureWatcher<index_storage::footprint>(widget);
        QObject::connect(measure, &QFutureWatcherBase::finished, widget, [=] {
            auto sizes = measure->result();
            measure->deleteLater();
            if (files->moving_indexes() || files->index_database() != database)
                return;
            const QLocale locale(
                Localization::language(service->settings.value("interface/language", "system").toString()));
            const auto format = [&](qint64 bytes) {
                if (bytes < 1024)
                    return QCoreApplication::translate("Fora.Deck", "%1 B").arg(locale.toString(bytes));
                return locale.formattedDataSize(bytes, 1, QLocale::DataSizeTraditionalFormat);
            };
            const auto total = sizes.names + sizes.content + sizes.temporary + sizes.models + sizes.history;
            int index = 0;
            for (const auto size : {sizes.names, sizes.content, sizes.temporary, sizes.models, sizes.history, total})
                values[index++]->setText(format(size));
            const auto limit =
                qBound(1, service->settings.value("content/quota", 4).toInt(), 256) * 1024LL * 1024 * 1024;
            auto explanation =
                QCoreApplication::translate("Fora.Deck", "The %1 limit in Smart search applies only to content.")
                    .arg(format(limit));
            if (sizes.reusable)
                explanation += ' ' + QCoreApplication::translate("Fora.Deck", "The index can reuse %1 without growing.")
                                         .arg(format(sizes.reusable));
            summary->setText(explanation);
        });
        measure->setFuture(QtConcurrent::run(index_storage::measure,
                                             QFileInfo(service->settings.fileName()).absolutePath(), database));
    };
    QObject::connect(move, &QPushButton::clicked, widget, [=] {
        const auto target = QFileDialog::getExistingDirectory(
            widget, QCoreApplication::translate("Fora.Deck", "Choose where to store search indexes"));
        if (!target.isEmpty() && !service->profile_busy() && !service->restart_required())
            files->move_indexes(target);
    });
    QObject::connect(retry, &QPushButton::clicked, files, &FileManager::reconnect_indexes);
    QObject::connect(rebuild, &QPushButton::clicked, widget, [=] {
        if (!service->profile_busy() && !service->restart_required() &&
            confirm(widget, QCoreApplication::translate("Fora.Deck", "Rebuild search indexes?"),
                    QCoreApplication::translate(
                        "Fora.Deck", "Search will use a new cache on this computer. Saved files, tags and favorites "
                                     "stay in your library. The disconnected drive will not be changed."),
                    QCoreApplication::translate("Fora.Deck", "Rebuild in profile")))
            files->rebuild_indexes();
    });
    QObject::connect(files, &FileManager::busy_changed, widget, refresh);
    QObject::connect(files, &FileManager::configuration_changed, widget, refresh);
    refresh();
    add_path(QCoreApplication::translate("Fora.Deck", "Settings file"), context.settings->fileName());
    auto *database = add_path(QCoreApplication::translate("Fora.Deck", "Catalog database"), {});
    const auto update_path = [=] { database->setPlainText(QDir::toNativeSeparators(service->library_path())); };
    QObject::connect(service, &DesktopService::catalog_changed, widget, update_path);
    update_path();
    layout->addStretch();
    return widget;
}

QListWidget *folder_setting(const ui_context &context, QWidget *widget, const QString &title, const QString &key,
                            bool allow_files) {
    settings_section(static_cast<QVBoxLayout *>(widget->layout()), title);
    auto *paths = new QListWidget;
    paths->setObjectName(key == "files/hidden_recent" ? "recent_exclusions"
                         : key == "discovery/folders" ? "application_shortcut_folders"
                         : key == "content/roots"     ? "smart_search_roots"
                         : allow_files                ? "file_search_exclusions"
                                                      : "file_search_roots");
    paths->setProperty("setting_key", key);
    paths->setAccessibleName(title);
    paths->setFixedHeight(appearance::scaled(*context.settings, 90));
    paths->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    if (key == "content/roots")
        QObject::connect(paths->model(), &QAbstractItemModel::rowsInserted, paths,
                         [paths](const QModelIndex &, int first, int last) {
                             for (int i = first; i <= last; ++i) {
                                 auto *item = paths->item(i);
                                 item->setData(Qt::UserRole, FileManager::content_volume(item->text()));
                             }
                         });
    paths->addItems(key == "content/roots" ? static_cast<DesktopService *>(context.service)->approved_content_folders()
                                           : context.settings->value(key).toStringList());
    widget->layout()->addWidget(paths);
    auto *empty = label(key == "content/roots" ? QCoreApplication::translate("Fora.Deck", "No folders selected yet")
                        : allow_files          ? QCoreApplication::translate("Fora.Deck", "No exclusions")
                                               : QCoreApplication::translate("Fora.Deck", "No additional folders"),
                        "muted");
    widget->layout()->addWidget(empty);
    const auto refresh_paths = [=] {
        paths->setVisible(paths->count() > 0);
        empty->setVisible(paths->count() == 0);
    };
    QObject::connect(paths->model(), &QAbstractItemModel::rowsInserted, paths, refresh_paths);
    QObject::connect(paths->model(), &QAbstractItemModel::rowsRemoved, paths, refresh_paths);
    refresh_paths();
    auto *tools = new AdaptiveToolbar;
    auto *add = button(QCoreApplication::translate("Fora.Deck", "Add folder"));
    auto *remove = button(QCoreApplication::translate("Fora.Deck", "Remove selected"));
    tools->addWidget(add);
    const auto append = [=](const QString &path) {
        if (!path.isEmpty() && paths->findItems(path, Qt::MatchExactly).isEmpty())
            paths->addItem(path);
    };
    QObject::connect(add, &QPushButton::clicked, widget, [=] {
        append(QFileDialog::getExistingDirectory(widget, QCoreApplication::translate("Fora.Deck", "Add folder")));
    });
    if (allow_files) {
        auto *file = button(QCoreApplication::translate("Fora.Deck", "Add file"));
        tools->addWidget(file);
        QObject::connect(file, &QPushButton::clicked, widget, [=] {
            const auto selected =
                QFileDialog::getOpenFileNames(widget, QCoreApplication::translate("Fora.Deck", "Add file"));
            for (const auto &path : selected)
                append(path);
        });
    }
    tools->addWidget(remove);
    remove->setEnabled(false);
    QObject::connect(paths, &QListWidget::itemSelectionChanged, remove,
                     [=] { remove->setEnabled(!paths->selectedItems().isEmpty()); });
    QObject::connect(remove, &QPushButton::clicked, widget, [paths] {
        if (auto *selected = paths->selectedItems().value(0))
            delete paths->takeItem(paths->row(selected));
    });
    static_cast<QVBoxLayout *>(widget->layout())->addLayout(tools);
    return paths;
}

QWidget *file_settings(const ui_context &context, QWidget *) {
    auto *service = static_cast<DesktopService *>(context.service);
    auto *widget = page(QCoreApplication::translate("Fora.Deck", "File search"));
    auto *mode = new QComboBox;
    mode->setObjectName("file_search_mode");
    mode->setProperty("setting_key", "files/mode");
    mode->addItem(QCoreApplication::translate("Fora.Deck", "Off"), "off");
    mode->addItem(QCoreApplication::translate("Fora.Deck", "Selected folders only"), "selected");
    mode->addItem(QCoreApplication::translate("Fora.Deck", "Basic"), "basic");
    mode->addItem(QCoreApplication::translate("Fora.Deck", "Full (not recommended)"), "full");
    mode->setCurrentIndex(qMax(0, mode->findData(context.settings->value("files/mode", "off").toString())));
    setting_field(static_cast<QVBoxLayout *>(widget->layout()),
                  QCoreApplication::translate("Fora.Deck", "Indexing mode"), mode);
    auto *scope = label({}, "caption");
    scope->setObjectName("file_search_scope");
    widget->layout()->addWidget(scope);
    const auto describe_scope = [mode, scope] {
        const auto selected = FileManager::mode_from_setting(mode->currentData().toString());
        if (selected == file_search_mode::selected)
            scope->setText(QCoreApplication::translate(
                "Fora.Deck", "Only the folders selected here and in Smart search are indexed, including subfolders."));
        else if (selected == file_search_mode::basic)
            scope->setText(QCoreApplication::translate(
                "Fora.Deck", "Desktop, Documents and Downloads include all subfolders. Elsewhere, only drive roots and "
                             "their immediate subfolders are scanned."));
        else if (selected == file_search_mode::full)
            scope->setText(QCoreApplication::translate(
                "Fora.Deck", "All folders on accessible local drives are scanned. This can take a long time."));
        else
            scope->setText(QCoreApplication::translate(
                "Fora.Deck", "Choose an indexing mode and save to search files in both windows."));
    };
    QObject::connect(mode, &QComboBox::currentIndexChanged, scope, describe_scope);
    describe_scope();
    auto *limit_preset = new QComboBox;
    limit_preset->setObjectName("file_result_limit_preset");
    for (const int limit : {50, 100, FileManager::default_result_limit, 500, 1000})
        limit_preset->addItem(QString::number(limit), limit);
    limit_preset->addItem(QCoreApplication::translate("Fora.Deck", "Custom"), 0);
    auto *result_limit = new QSpinBox;
    result_limit->setObjectName("file_result_limit");
    result_limit->setProperty("setting_key", "files/result_limit");
    result_limit->setRange(1, FileManager::max_result_limit);
    result_limit->setValue(context.settings->value("files/result_limit", FileManager::default_result_limit).toInt());
    const auto preset = limit_preset->findData(result_limit->value());
    limit_preset->setCurrentIndex(preset >= 0 ? preset : limit_preset->count() - 1);
    auto *limit_control = new QWidget;
    limit_control->setFocusProxy(limit_preset);
    auto *limit_layout = new QHBoxLayout(limit_control);
    limit_layout->setContentsMargins(0, 0, 0, 0);
    limit_layout->addWidget(limit_preset);
    limit_layout->addWidget(result_limit);
    result_limit->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Custom file result limit"));
    result_limit->setVisible(preset < 0);
    QObject::connect(limit_preset, &QComboBox::currentIndexChanged, result_limit, [=] {
        const auto value = limit_preset->currentData().toInt();
        result_limit->setVisible(value == 0);
        if (value)
            result_limit->setValue(value);
        else
            result_limit->setFocus();
    });
    const auto limit_label = QCoreApplication::translate("Fora.Deck", "Maximum results in the Files tab");
    limit_preset->setAccessibleName(limit_label);
    setting_field(static_cast<QVBoxLayout *>(widget->layout()), limit_label, limit_control);
    folder_setting(context, widget, QCoreApplication::translate("Fora.Deck", "Folders to search recursively"),
                   "files/roots", false);
    folder_setting(context, widget, QCoreApplication::translate("Fora.Deck", "Excluded folders and files"),
                   "files/exclusions", true);
    widget->layout()->addWidget(label(
        QCoreApplication::translate("Fora.Deck", "Exclusions override additional folders and apply to all subfolders."),
        "caption"));
    settings_section(static_cast<QVBoxLayout *>(widget->layout()),
                     QCoreApplication::translate("Fora.Deck", "Search updates"));
    auto *details = button(QCoreApplication::translate("Fora.Deck", "File index diagnostics"), "quiet", "chevron_down");
    details->setObjectName("show_index_diagnostics");
    details->setCheckable(true);
    auto *diagnostics = new QPlainTextEdit;
    diagnostics->setObjectName("file_index_diagnostics");
    diagnostics->setReadOnly(true);
    diagnostics->setProperty("rounded_surface", true);
    diagnostics->setAccessibleName(QCoreApplication::translate("Fora.Deck", "File index diagnostics"));
    diagnostics->hide();
    const auto update_details = [=] {
        if (details->isChecked())
            diagnostics->setPlainText(service->files->diagnostics_text());
    };
    QObject::connect(service->files, &FileManager::status_changed, diagnostics, update_details);
    QObject::connect(details, &QPushButton::toggled, diagnostics, [=](bool visible) {
        const QString icon = visible ? "chevron_up" : "chevron_down";
        details->setProperty("appearance_icon", icon);
        details->setIcon(appearance::icon(icon));
        diagnostics->setVisible(visible);
        update_details();
        if (visible)
            diagnostics->setFocus(Qt::TabFocusReason);
    });
    auto *scan = button(QCoreApplication::translate("Fora.Deck", "Refresh file index"), nullptr, "refresh");
    settings_actions(static_cast<QVBoxLayout *>(widget->layout()),
                     {scan, index_activity::action(*service, widget), details});
    widget->layout()->addWidget(diagnostics);
    QObject::connect(scan, &QPushButton::clicked, service->files, &FileManager::rescan);
    auto *scan_hint =
        label(QCoreApplication::translate(
                  "Fora.Deck", "Save changes before refreshing the index. You can keep searching during a scan."),
              "caption");
    widget->layout()->addWidget(scan_hint);
    const auto refresh_diagnostics = [=] {
        const bool enabled = service->files->is_enabled();
        diagnostics->setFixedHeight(appearance::scaled(*context.settings, enabled ? 180 : 48));
        scan->setEnabled(enabled);
        scan_hint->setVisible(enabled);
    };
    QObject::connect(service->files, &FileManager::configuration_changed, widget, refresh_diagnostics);
    refresh_diagnostics();
    folder_setting(context, widget, QCoreApplication::translate("Fora.Deck", "Hide folders from recent files"),
                   "files/hidden_recent", false);
    auto *clear_recent = button(QCoreApplication::translate("Fora.Deck", "Clear recent items"));
    clear_recent->setObjectName("clear_recent");
    settings_actions(static_cast<QVBoxLayout *>(widget->layout()), {clear_recent});
    widget->layout()->addWidget(
        label(QCoreApplication::translate(
                  "Fora.Deck", "Hides previous items in quick search. Your files and opening counts stay unchanged."),
              "caption"));
    QObject::connect(clear_recent, &QPushButton::clicked, service, &DesktopService::clear_recent);
    service_settings::append(*service, widget);
    static_cast<QVBoxLayout *>(widget->layout())->addStretch(1);
    return widget;
}

void target_control(QVBoxLayout *layout, const QString &name, QSpinBox *value) {
    auto *row = new QWidget;
    auto *fields = new QHBoxLayout(row);
    fields->setContentsMargins(0, 0, 0, 0);
    fields->setSpacing(12);
    auto *slider = new SettingsSlider(value->minimum(), value->maximum());
    slider->setAccessibleName(name);
    slider->setValue(value->value());
    slider->setPageStep(qMax(1, (slider->maximum() - slider->minimum()) / 20));
    value->setButtonSymbols(QAbstractSpinBox::NoButtons);
    value->setAlignment(Qt::AlignCenter);
    value->setAccessibleName(name);
    value->setFixedWidth(value->fontMetrics().horizontalAdvance("1024 MiB/s") + 32);
    fields->addWidget(slider, 1);
    fields->addWidget(value);
    row->setFocusProxy(slider);
    QObject::connect(slider, &QSlider::valueChanged, value, &QSpinBox::setValue);
    QObject::connect(value, &QSpinBox::valueChanged, slider, &QSlider::setValue);
    setting_field(layout, name, row);
}

void processing_settings(QWidget *page, DesktopService &service) {
    auto *layout = static_cast<QVBoxLayout *>(page->layout());
    auto *files = service.files;
    settings_section(layout, QCoreApplication::translate("Processing", "Background load"));
    auto *mode = choices(page, service.settings, "content/load/profile",
                         QCoreApplication::translate("Processing", "Speed profile"),
                         {{QCoreApplication::translate("Processing", "Automatic"), "automatic"},
                          {QCoreApplication::translate("Processing", "Economy"), "economy"},
                          {QCoreApplication::translate("Processing", "Balanced"), "balanced"},
                          {QCoreApplication::translate("Processing", "Performance"), "performance"},
                          {QCoreApplication::translate("Processing", "Custom"), "custom"}},
                         "automatic");
    mode->setObjectName("processing_profile");
    auto *hint = label({}, "caption");
    layout->addWidget(hint);
    auto *custom = new QWidget;
    auto *limits = new QVBoxLayout(custom);
    limits->setContentsMargins(0, 0, 0, 0);
    const auto add = [&](const QString &field, const QString &name, int value, int lo, int hi) {
        auto *box = new QSpinBox;
        box->setProperty("setting_key", "content/load/" + field);
        box->setObjectName("limit_" + field);
        box->setRange(lo, hi);
        box->setValue(value);
        box->setSuffix(field == "disk_mib" ? QCoreApplication::translate("Processing", " MiB/s")
                                           : QStringLiteral(" %"));
        target_control(limits, name, box);
    };
    const auto saved = processing_budget::read_preferences(service.settings).custom;
    add("cpu", QCoreApplication::translate("Processing", "Processor"), saved.cpu, 1, 100);
    add("ram", QCoreApplication::translate("Processing", "Memory"), saved.ram, 5, 90);
    add("disk_mib", QCoreApplication::translate("Processing", "Disk"), saved.disk_mib, 1, 1024);
    add("gpu", QCoreApplication::translate("Processing", "Graphics processor"), saved.gpu, 0, 100);
    add("vram", QCoreApplication::translate("Processing", "Video memory"), saved.vram, 0, 90);
    limits->addWidget(
        label(QCoreApplication::translate("Processing", "Targets apply between tasks. Analysis currently uses the CPU. "
                                                        "Graphics limits are saved for compatible engines."),
              "caption"));
    layout->addWidget(custom);
    const auto explain = [=] {
        const auto key = mode->currentData().toString();
        custom->setVisible(key == "custom");
        hint->setText(
            key == "custom"
                ? QCoreApplication::translate("Processing", "Set a share of total capacity for each resource.")
            : key == "economy"
                ? QCoreApplication::translate("Processing", "Keep CPU use near 5% or less, even when idle.")
            : key == "balanced"
                ? QCoreApplication::translate("Processing", "Use up to 20% of the CPU when there is room.")
            : key == "performance"
                ? QCoreApplication::translate("Processing", "Finish sooner when power and system load allow.")
                : QCoreApplication::translate(
                      "Processing", "Slow down during games or on battery and speed up when the computer is free."));
    };
    QObject::connect(mode, &QComboBox::currentIndexChanged, page, explain);
    explain();
    auto *effective = label({});
    auto *usage = label({}, "caption");
    layout->addWidget(effective);
    layout->addWidget(usage);
    const auto update = [=] {
        effective->setText(index_activity::allocation(*files));
        effective->setVisible(!effective->text().isEmpty());
        usage->setText(index_activity::consumption(*files));
        usage->setVisible(!usage->text().isEmpty());
    };
    QObject::connect(files, &FileManager::processing_changed, page, update);
    QObject::connect(files, &FileManager::content_status_changed, page, update);
    update();
}

QWidget *smart_search_settings(const ui_context &context, QWidget *) {
    auto *service = static_cast<DesktopService *>(context.service);
    auto *files = service->files;
    auto *model = files->models();
    auto *widget = page(QCoreApplication::translate("Fora.Deck", "Smart search"));
    auto *layout = static_cast<QVBoxLayout *>(widget->layout());
    auto *enabled = new SettingsCheckBox(QCoreApplication::translate("Fora.Deck", "Search file contents"));
    enabled->setObjectName("smart_search_enabled");
    enabled->setProperty("setting_key", "content/enabled");
    enabled->setChecked(
        context.settings->value("content/enabled", context.settings->value("files/mode") != "selected").toBool());
    // Visiting this page must not turn a mode-specific default into a lasting grant.
    enabled->setProperty("follows_mode", !context.settings->contains("content/enabled"));
    QObject::connect(enabled, &QCheckBox::toggled, enabled, [enabled] { enabled->setProperty("follows_mode", false); });
    auto *sources = label({}, "muted");
    sources->setObjectName("smart_search_summary");
    layout->addWidget(sources);
    layout->addWidget(enabled);
    layout->addWidget(label(
        QCoreApplication::translate("Fora.Deck",
                                    "In Files, enter words from a document or describe a photo or video scene. "
                                    "Processing stays local. Source code, programs and system files are excluded."),
        "caption"));
    layout->addWidget(
        label(QCoreApplication::translate(
                  "Fora.Deck",
                  "Uses the same folders and exclusions as File search. Full mode includes all indexed local drives."),
              "caption"));
    auto *limited = new SettingsCheckBox(QCoreApplication::translate("Fora.Deck", "Limit to selected folders"));
    limited->setObjectName("smart_search_limited");
    limited->setProperty("setting_key", "content/limited");
    limited->setChecked(service->limit_content_folders());
    layout->addWidget(limited);
    auto *selection = new QWidget;
    auto *selection_layout = new QVBoxLayout(selection);
    selection_layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(selection);
    selection->setVisible(limited->isChecked());
    QObject::connect(limited, &QCheckBox::toggled, selection, &QWidget::setVisible);
    auto *folders = folder_setting(context, selection, QCoreApplication::translate("Fora.Deck", "Folders to index"),
                                   "content/roots", false);
    if (folders->count() < context.settings->value("content/roots").toStringList().size())
        selection_layout->addWidget(
            label(QCoreApplication::translate(
                      "Fora.Deck", "Some folders are unavailable or have moved. Select them again to allow indexing."),
                  "caption"));
    selection_layout->addWidget(
        label(QCoreApplication::translate(
                  "Fora.Deck", "Save to index these folders and their subfolders. File search exclusions apply."),
              "caption"));
    auto *scope_note =
        label(QCoreApplication::translate("Fora.Deck",
                                          "Saving your first folder enables file search only in the selected folders."),
              "caption");
    scope_note->setVisible(!files->is_enabled() && !folders->count());
    selection_layout->addWidget(scope_note);
    settings_section(layout, QCoreApplication::translate("Fora.Deck", "Search sources"));
    checkbox(widget, *context.settings, "content/documents", QCoreApplication::translate("Fora.Deck", "Document text"),
             true);
    auto *photos = checkbox(widget, *context.settings, "content/photos",
                            QCoreApplication::translate("Fora.Deck", "Photo descriptions"), true);
    auto *video = checkbox(widget, *context.settings, "content/video",
                           QCoreApplication::translate("Fora.Deck", "Video scenes"), true);
    auto *ocr = checkbox(widget, *context.settings, "content/ocr",
                         QCoreApplication::translate("Fora.Deck", "Text in images (OCR)"), false);
    ocr->setObjectName("smart_search_ocr");
    auto *ocr_status = label(DesktopService::recognition_status(), "caption");
    ocr_status->setObjectName("ocr_languages");
    layout->addWidget(ocr_status);
    auto *speech = checkbox(widget, *context.settings, "content/speech",
                            QCoreApplication::translate("Fora.Deck", "Speech in audio and video"), false);
    speech->setObjectName("smart_search_speech");
    settings_section(layout, QCoreApplication::translate("ModelCatalog", "Local models"));
    auto *model_status = label({}, "caption");
    model_status->setObjectName("smart_search_model_status");
    layout->addWidget(model_status);
    auto *manage = button(QCoreApplication::translate("ModelCatalog", "Manage models…"), nullptr, "settings");
    manage->setObjectName("manage_local_models");
    settings_actions(layout, {manage});
    QObject::connect(manage, &QPushButton::clicked, widget, [=] {
        const auto initial =
            speech->isChecked() && model->speech_model().isEmpty() ? model_task::speech : model_task::visuals;
        local_models::open(*service, widget, initial);
    });
    settings_section(layout, QCoreApplication::translate("Fora.Deck", "Content index"));
    QList<QPair<QString, QVariant>> policies{
        {QCoreApplication::translate("Fora.Deck", "In the background"), "background"},
        {QCoreApplication::translate("Fora.Deck", "Manually"), "manual"}};
#ifdef Q_OS_WIN
    policies.append({QCoreApplication::translate("Fora.Deck", "After 5 minutes of inactivity"), "idle"});
#endif
    choices(widget, *context.settings, "content/policy", QCoreApplication::translate("Fora.Deck", "When to index"),
            policies, "background");
    const auto selected_games = context.settings->value("content/games").toStringList();
    auto *games = new QListWidget;
    games->setObjectName("smart_search_games");
    games->setProperty("setting_key", "content/games");
    games->setFixedHeight(appearance::scaled(*context.settings, 96));
    games->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Pause while these applications are running"));
    for (const auto &app : service->catalog().applications) {
        const auto id = QString::number(app.id);
        auto *item = new QListWidgetItem(app.name, games);
        item->setData(Qt::UserRole, id);
        item->setCheckState(selected_games.contains(id) ? Qt::Checked : Qt::Unchecked);
        if (Application::target_kind(app) == "steam")
            item->setText(app.name + QStringLiteral(" · Steam"));
    }
    auto *show_games = new SettingsCheckBox(games->accessibleName());
    show_games->setChecked(!selected_games.isEmpty());
    games->setVisible(show_games->isChecked());
    layout->addWidget(show_games);
    layout->addWidget(games);
    QObject::connect(show_games, &QCheckBox::toggled, games, &QWidget::setVisible);
    auto *quota = new QSpinBox;
    quota->setObjectName("smart_search_quota");
    quota->setProperty("setting_key", "content/quota");
    quota->setRange(1, 256);
    quota->setValue(context.settings->value("content/quota", 4).toInt());
    target_control(layout, QCoreApplication::translate("Fora.Deck", "Index limit (GiB)"), quota);
    auto *storage = label({}, "caption");
    layout->addWidget(storage);
    auto *status = label({}, "caption");
    status->setObjectName("smart_search_status");
    layout->addWidget(status);
    auto *pause = button({});
    pause->setObjectName("smart_search_pause");
    auto *clear = button(QCoreApplication::translate("Fora.Deck", "Clear content index"));
    clear->setObjectName("smart_search_clear");
    settings_actions(layout, {pause, index_activity::action(*service, widget), clear});
    processing_settings(widget, *service);
    layout->addStretch();
    const auto refresh = [=] {
        const bool writable = !service->restart_required() && !service->profile_busy();
        manage->setEnabled(writable);
        QStringList selected;
        for (auto task : {model_task::visuals, model_task::speech, model_task::text, model_task::speakers}) {
            if (const auto *pack = model->find(model->selected(task)))
                selected.append(pack->name);
        }
        if (!model->external_speech().isEmpty())
            selected.append(QCoreApplication::translate("ModelCatalog", "Whisper from disk"));
        auto summary = selected.isEmpty()
                           ? QCoreApplication::translate("ModelCatalog",
                                                         "No model selected. Names and document text need no download.")
                           : QCoreApplication::translate("ModelCatalog", "In use · %1").arg(selected.join(", "));
        if (speech->isChecked() && model->speech_model().isEmpty())
            summary +=
                '\n' + QCoreApplication::translate("ModelCatalog", "Choose a speech model to find spoken words.");
        if (model->busy())
            summary += '\n' + model->status();
        else if (!model->error().isEmpty())
            summary += '\n' + model->error();
        model_status->setText(summary);
        if (!files->is_enabled())
            sources->setText(QCoreApplication::translate(
                "Fora.Deck", "File search is off. Choose a folder below or enable File search to start indexing."));
        else {
            QStringList roots;
            for (const auto &source : files->sources())
                if (source.state != "unavailable")
                    roots.append(QDir::toNativeSeparators(source.root));
            const auto checked_roots = files->analysis_scope().roots;
            sources->setText(QCoreApplication::translate("Fora.Deck", "Connected folders · %1   Content search · %2")
                                 .arg(roots.size())
                                 .arg(checked_roots.size()) +
                             "\n" + files->content_status());
            sources->setToolTip(roots.join('\n'));
        }
        status->setText(files->content_status());
        storage->setText(
            QCoreApplication::translate("Fora.Deck", "Index on disk: %1")
                .arg(QLocale(Localization::language(context.settings->value("interface/language", "system").toString()))
                         .formattedDataSize(content_index::bytes_used(files->analysis_scope().database))));
        pause->setText(files->content_paused() ? QCoreApplication::translate("Fora.Deck", "Resume indexing")
                                               : QCoreApplication::translate("Fora.Deck", "Pause indexing"));
        pause->setEnabled(writable && files->content_available());
        clear->setEnabled(writable && content_index::has_files(files->analysis_scope().database));
    };
    QObject::connect(clear, &QPushButton::clicked, files, &FileManager::clear_content_index);
    QObject::connect(pause, &QPushButton::clicked, files, [files] { files->pause_content(!files->content_paused()); });
    QObject::connect(model, &ContentModels::progress, widget, refresh);
    QObject::connect(files, &FileManager::content_status_changed, widget, refresh);
    QObject::connect(service, &DesktopService::profile_state_changed, widget, refresh);
    for (auto *feature : {static_cast<QCheckBox *>(enabled), photos, video, speech})
        QObject::connect(feature, &QCheckBox::toggled, widget, refresh);
    QObject::connect(files, &FileManager::configuration_changed, widget, refresh);
    QObject::connect(files, &FileManager::index_refreshed, widget, refresh);
    refresh();
    return widget;
}

QWidget *plugins(const ui_context &context, QWidget *parent) {
    auto *dialog = new QDialog(parent);
    dialog->setWindowTitle(QCoreApplication::translate("Fora.Deck", "Plugins"));
    dialog->setProperty("foradeckPluginProtected", true);
    auto *layout = new QVBoxLayout(dialog);
    if (auto *manager = context.window->findChild<PluginManager *>(QString{}, Qt::FindDirectChildrenOnly))
        layout->addWidget(manager->create_page(dialog));
    return dialog;
}

QPushButton *external_link(const ui_context &context, const QString &title, const QUrl &url) {
    auto *link = button(title, nullptr, "external");
    link->setToolTip(url.toString());
    auto *service = static_cast<DesktopService *>(context.service);
    QObject::connect(link, &QPushButton::clicked, service, [service, url] {
        if (!desktop_platform::open_url(url))
            service->notify(
                QCoreApplication::translate("Fora.Deck", "Could not open %1 in the browser.").arg(url.toString()));
    });
    return link;
}

QPushButton *website_link(const ui_context &context) {
    return external_link(context, QStringLiteral("forasource.github.io"), QUrl("https://forasource.github.io/"));
}

QPushButton *documentation_link(const ui_context &context) {
    return external_link(context, QCoreApplication::translate("Fora.Deck", "Documentation"),
                         QUrl("https://github.com/ForaSource/Fora.Deck/blob/main/docs/README.md"));
}

QWidget *help_page(const ui_context &context, QWidget *) {
    auto *widget = page(QCoreApplication::translate("Fora.Deck", "Quick help"));
    auto *layout = static_cast<QVBoxLayout *>(widget->layout());
    settings_actions(
        layout, {action_button(context.actions.value("tutorial")), documentation_link(context), website_link(context)});
    const QList<QPair<QString, QString>> topics{
        {QCoreApplication::translate("Fora.Deck", "Search"),
         QCoreApplication::translate("Fora.Deck",
                                     "Search by name or alias. Add #work to include a tag or -#games to exclude one. "
                                     "Hold Ctrl or Shift to select several entries and edit their tags together.")},
        {QCoreApplication::translate("Fora.Deck", "Quick search"),
         QCoreApplication::translate(
             "Fora.Deck",
             "Type @ to find a workspace. Enter a calculation like (2 + 3) * 4 and press Enter to copy the result.")},
        {QCoreApplication::translate("Fora.Deck", "Files"),
         QCoreApplication::translate("Fora.Deck", "Enable file search in settings and switch to Files. Try *.pdf for "
                                                  "all PDFs or report-??.txt for two characters after the dash.")},
        {QCoreApplication::translate("Fora.Deck", "Keyboard shortcuts"),
         QCoreApplication::translate("Fora.Deck", "Change shortcuts in Settings → Keyboard shortcuts. You can also "
                                                  "assign one in the application editor.")}};
    for (const auto &topic : topics) {
        settings_section(layout, topic.first);
        layout->addWidget(label(topic.second));
    }
    layout->addStretch(1);
    return widget;
}

QWidget *about(const ui_context &context, QWidget *) {
    auto *widget = page(QCoreApplication::translate("Fora.Deck", "About"));
    auto *layout = static_cast<QVBoxLayout *>(widget->layout());
    auto *identity = new QHBoxLayout;
    identity->setSpacing(16);
    auto *logo = new QLabel;
    const auto logo_size = appearance::scaled(*context.settings, 64);
    const auto update_logo = [logo, logo_size] {
        logo->setPixmap(QGuiApplication::windowIcon().pixmap(logo_size, logo_size));
    };
    QObject::connect(static_cast<DesktopService *>(context.service), &DesktopService::theme_images_changed, logo,
                     update_logo);
    update_logo();
    identity->addWidget(logo, 0, Qt::AlignVCenter);
    auto *title = new QVBoxLayout;
    title->setSpacing(4);
    title->addWidget(label(QGuiApplication::applicationDisplayName(), "brand"));
    auto *version = label(
        QCoreApplication::translate("Fora.Deck", "Version %1 · ForaSource").arg(QCoreApplication::applicationVersion()),
        "muted");
    version->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    title->addWidget(version);
    title->addWidget(
        label(QCoreApplication::translate("Fora.Deck", "Application launcher and file search for Windows and Linux"),
              "muted"));
    identity->addLayout(title, 1);
    layout->addLayout(identity);
    auto *github = external_link(context, QStringLiteral("GitHub"), QUrl("https://github.com/ForaSource/Fora.Deck"));
    settings_actions(layout, {website_link(context), documentation_link(context), github});
    settings_section(layout, QCoreApplication::translate("Fora.Deck", "Support"));
    auto *issues = external_link(context, QCoreApplication::translate("Fora.Deck", "Report an issue"),
                                 QUrl("https://github.com/ForaSource/Fora.Deck/issues"));
    auto *copy = button(QCoreApplication::translate("Fora.Deck", "Copy version and environment"), nullptr, "copy");
    settings_actions(layout, {issues, copy});
    QObject::connect(copy, &QPushButton::clicked, widget, [=] {
        const auto text =
            QCoreApplication::translate("Fora.Deck",
                                        "Fora.Deck %1\nOS: %2\nArchitecture: %3\nQt: %4\nSession: %5\nMode: %6")
                .arg(QCoreApplication::applicationVersion(), QSysInfo::prettyProductName(),
                     QSysInfo::currentCpuArchitecture(), QString::fromLatin1(qVersion()),
                     QGuiApplication::platformName(),
                     application_paths::portable_mode() ? QStringLiteral("portable") : QStringLiteral("installed"));
        QGuiApplication::clipboard()->setText(text);
        static_cast<DesktopService *>(context.service)
            ->notify(QCoreApplication::translate("Fora.Deck", "Version and environment copied."));
    });
    settings_section(layout, QCoreApplication::translate("Fora.Deck", "Technologies and licenses"));
    layout->addWidget(label(QCoreApplication::translate(
                                "Fora.Deck", "Qt %1 · C++23 · SQLite · QtKeychain\nFora.Deck — MIT · Inter — OFL 1.1")
                                .arg(QString::fromLatin1(qVersion())),
                            "muted"));
    layout->addStretch(1);
    return widget;
}

QWidget *update_page(const ui_context &context, QWidget *) {
    auto *service = static_cast<DesktopService *>(context.service);
    auto *widget = page(QCoreApplication::translate("Fora.Deck", "Update"));
    auto *layout = static_cast<QVBoxLayout *>(widget->layout());
    // The checker and its cache outlive the settings window.
    auto *updates = &service->updates;
    auto request_started = std::make_shared<bool>(false);
    QObject::connect(widget, &QObject::destroyed, updates, [updates, request_started] {
        // Closing settings does not cancel the automatic startup check.
        if (*request_started)
            updates->cancel();
    });
    const auto version = QCoreApplication::applicationVersion();
    if (!version.isEmpty())
        layout->addWidget(
            label(QCoreApplication::translate("Fora.Deck", "Current version: %1").arg(version), "subheading"));
    auto *channel = new QComboBox;
    channel->addItem(QCoreApplication::translate("Fora.Deck", "Stable"), "stable");
    channel->addItem(QCoreApplication::translate("Fora.Deck", "Preview"), "preview");
    channel->setCurrentIndex(channel->findData(updates->channel()));
    auto *check_update = button(QCoreApplication::translate("Fora.Deck", "Check for updates"), nullptr, "refresh");
    check_update->setObjectName("check_update");
    auto *update_status =
        label(QCoreApplication::translate("Fora.Deck",
                                          "Fora.Deck checks GitHub at startup. Downloads require your confirmation."),
              "muted");
    auto *update_progress = new QProgressBar;
    update_progress->setObjectName("update_progress");
    update_progress->setTextVisible(false);
    update_progress->setFixedHeight(8);
    auto *percentage = label("");
    percentage->setObjectName("update_percentage");
    percentage->setWordWrap(false);
    percentage->hide();
    update_progress->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Update download progress"));
    update_progress->hide();
    auto *cancel_update = button(QCoreApplication::translate("Fora.Deck", "Cancel check"));
    cancel_update->setObjectName("cancel_update");
    cancel_update->setAutoDefault(false);
    cancel_update->hide();
    auto *release_button =
        button(QCoreApplication::translate("Fora.Deck", "Open release on GitHub ↗"), nullptr, "external");
    release_button->hide();
    auto *install_update = button(QCoreApplication::translate("Fora.Deck", "Update now"), "primary", "download");
    install_update->setAutoDefault(false);
    install_update->hide();
    auto *status_row = new QHBoxLayout;
    status_row->setSpacing(12);
    status_row->addWidget(update_status, 1);
    status_row->addWidget(percentage);
    status_row->addWidget(cancel_update);
    layout->addLayout(status_row);
    layout->addWidget(update_progress);
    auto *actions = new QWidget;
    auto *update_actions = new AdaptiveToolbar;
    update_actions->addWidget(install_update);
    update_actions->addWidget(check_update);
    update_actions->addWidget(release_button);
    actions->setLayout(update_actions);
    layout->addWidget(actions);
    settings_section(layout, QCoreApplication::translate("Fora.Deck", "Update channel"));
    channel->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Update channel"));
    layout->addWidget(channel);
    layout->addWidget(label(
        QCoreApplication::translate(
            "Fora.Deck",
            "Preview includes test versions. Switching channels immediately cancels any current check or download."),
        "muted"));
    auto *tokens = GithubTokenStore::for_profile(*context.settings, *service);
    auto *token = new QLineEdit;
    token->setEchoMode(QLineEdit::Password);
    token->setMaxLength(1024);
    token->setValidator(new QRegularExpressionValidator(QRegularExpression("[A-Za-z0-9_]*"), token));
    token->setPlaceholderText(QCoreApplication::translate("Fora.Deck", "Paste a token"));
    const auto token_title = QCoreApplication::translate("Fora.Deck", "Personal GitHub token (optional)");
    settings_section(layout, token_title);
    token->setAccessibleName(token_title);
    auto *token_status = label({}, "muted");
    token_status->setObjectName("github_token_status");
    layout->addWidget(token_status);
    layout->addWidget(token);
    auto *save_token = button(QCoreApplication::translate("Fora.Deck", "Save token"));
    auto *remove_token = button(QCoreApplication::translate("Fora.Deck", "Delete token"));
    save_token->setObjectName("save_github_token");
    remove_token->setObjectName("delete_github_token");
    // Pressing Enter in the token field must not save the token instead of the regular settings.
    save_token->setAutoDefault(false);
    remove_token->setAutoDefault(false);
    settings_actions(layout, {save_token, remove_token});
    layout->addWidget(label(
        QCoreApplication::translate(
            "Fora.Deck", "Use a token without extra permissions. Saving or deleting it takes effect immediately."),
        "caption"));
    QObject::connect(channel, &QComboBox::currentIndexChanged, widget,
                     [=] { updates->set_channel(channel->currentData().toString()); });
    QObject::connect(updates, &UpdateChecker::channel_changed, widget, [=] {
        channel->setCurrentIndex(channel->findData(updates->channel()));
        release_button->hide();
        install_update->hide();
        update_status->setText(QCoreApplication::translate("Fora.Deck", "Channel changed. Check for updates."));
    });
    auto open_release = [=] {
        if (!desktop_platform::open_url(updates->available_release_url()))
            update_status->setText(
                QCoreApplication::translate("Fora.Deck", "Could not open the release in a browser."));
    };
    QObject::connect(release_button, &QPushButton::clicked, widget, open_release);
    auto refresh_token_controls = [=] {
        const auto message = tokens->pending_message();
        if (!message.isEmpty())
            token_status->setText(message);
        else
            token_status->setText(
                tokens->has_token()
                    ? QCoreApplication::translate("Fora.Deck", "Token saved in the system credential store.")
                    : QCoreApplication::translate("Fora.Deck",
                                                  "No token saved. Add one if you reach the GitHub request limit."));
        const bool idle =
            !updates->is_busy() && !tokens->is_busy() && !service->profile_busy() && !service->restart_required();
        channel->setEnabled(!service->profile_busy() && !service->restart_required() && !tokens->is_busy());
        token->setEnabled(idle);
        save_token->setEnabled(idle && !token->text().isEmpty() && token->hasAcceptableInput());
        remove_token->setEnabled(idle && tokens->has_token());
        check_update->setEnabled(idle);
        install_update->setEnabled(idle);
    };
    QObject::connect(token, &QLineEdit::textChanged, widget, refresh_token_controls);
    QObject::connect(tokens, &GithubTokenStore::busy_changed, widget, refresh_token_controls);
    QObject::connect(updates, &UpdateChecker::busy_changed, widget, refresh_token_controls);
    QObject::connect(service, &DesktopService::profile_state_changed, widget, refresh_token_controls);
    refresh_token_controls();
    QObject::connect(save_token, &QPushButton::clicked, widget, [=] { tokens->save(token->text()); });
    QObject::connect(remove_token, &QPushButton::clicked, tokens, &GithubTokenStore::remove);
    QObject::connect(tokens, &GithubTokenStore::changed, token, &QLineEdit::clear);
    QObject::connect(tokens, &GithubTokenStore::failed, widget, [=](const QString &message) {
        token_status->setText(message);
        update_progress->hide();
        percentage->hide();
        update_status->setText(message);
    });
    QObject::connect(tokens, &GithubTokenStore::read_finished, widget, [=](const QString &value) {
        const bool was_busy = updates->is_busy();
        updates->check(value);
        // Token retrieval may finish after the background request has started.
        *request_started = !was_busy && updates->is_busy();
    });
    const auto refresh_update_actions = [=] {
        const bool busy = updates->is_busy();
        cancel_update->setVisible(busy);
        actions->setVisible(!busy);
        if (busy) {
            cancel_update->setText(QCoreApplication::translate("Fora.Deck", "Cancel check"));
            update_status->setText(QCoreApplication::translate("Fora.Deck", "Checking for updates…"));
            update_progress->setRange(0, 0);
            update_progress->show();
        } else {
            *request_started = false;
            update_progress->hide();
            percentage->hide();
        }
    };
    QObject::connect(updates, &UpdateChecker::busy_changed, widget, refresh_update_actions);
    refresh_update_actions();
    QObject::connect(check_update, &QPushButton::clicked, widget, [=] {
        release_button->hide();
        install_update->hide();
        update_status->setText(QCoreApplication::translate("Fora.Deck", "Checking for updates…"));
        update_progress->setRange(0, 0);
        update_progress->show();
        tokens->read();
    });
    QObject::connect(cancel_update, &QPushButton::clicked, widget, [=] {
        updates->cancel();
        update_status->setText(QCoreApplication::translate("Fora.Deck", "Update cancelled."));
    });
    QObject::connect(updates, &UpdateChecker::failed, widget,
                     [=](const QString &message) { update_status->setText(message); });
    QObject::connect(updates, &UpdateChecker::operation_changed, widget, [=](const operation_result &result) {
        if (result.state == operation_state::cancelled)
            update_status->setText(QCoreApplication::translate("Fora.Deck", "Update cancelled."));
    });
    QObject::connect(updates, &UpdateChecker::up_to_date, widget, [=](const bool releases_exist) {
        update_status->setText(
            releases_exist
                ? QCoreApplication::translate("Fora.Deck", "You are using the latest available version.")
                : QCoreApplication::translate("Fora.Deck", "No releases with a supported version were found."));
    });
    QObject::connect(
        updates, &UpdateChecker::download_progress, widget, [=](const qint64 received, const qint64 total) {
            if (percentage->isHidden())
                cancel_update->setText(QCoreApplication::translate("Fora.Deck", "Cancel download"));
            const int percent = static_cast<int>(received * 100 / total);
            update_progress->setRange(0, 100);
            update_progress->setValue(percent);
            percentage->setText(QString::number(percent) + '%');
            percentage->show();
            update_progress->show();
            update_status->setText(QCoreApplication::translate("Fora.Deck", "Downloading update… %1 / %2 MiB")
                                       .arg(received / (1024.0 * 1024.0), 0, 'f', 1)
                                       .arg(total / (1024.0 * 1024.0), 0, 'f', 1));
        });
    auto show_available_update = [=] {
        release_button->setVisible(updates->can_install());
        install_update->setText(
            QCoreApplication::translate("Fora.Deck", updates->can_install() ? "Update now" : "Open release"));
        const auto icon_name = updates->can_install() ? "download" : "external";
        install_update->setProperty("appearance_icon", icon_name);
        install_update->setIcon(appearance::icon(icon_name, QColor("#181A1D")));
        install_update->show();
        update_status->setText(QCoreApplication::translate("Fora.Deck", "New version available: %1 (%2 channel)")
                                   .arg(updates->available_version(), channel->currentText()));
    };
    QObject::connect(updates, &UpdateChecker::update_available, widget, show_available_update);
    if (!updates->available_version().isEmpty())
        show_available_update();
    QObject::connect(install_update, &QPushButton::clicked, widget, [=] {
        if (updates->is_busy() || tokens->is_busy() || updates->available_version().isEmpty())
            return;
        if (updates->can_install()) {
            if (confirm(widget, QCoreApplication::translate("Fora.Deck", "Fora.Deck update"),
                        QCoreApplication::translate(
                            "Fora.Deck", "A new version is available: %1 (current: %2). Update now?\n\n"
                                         "Fora.Deck will download and verify the installer, then close. "
                                         "Complete the update in the installation wizard. Your library and settings "
                                         "will be kept. Save any unsaved edits before continuing.")
                            .arg(updates->available_version(), QCoreApplication::applicationVersion()),
                        QCoreApplication::translate("Fora.Deck", "Update now"))) {
                *request_started = true;
                updates->download();
            }
        } else if (confirm(widget, QCoreApplication::translate("Fora.Deck", "Fora.Deck update"),
                           QCoreApplication::translate(
                               "Fora.Deck",
                               "A new version is available: %1 (current: %2). Open the release on GitHub?\n\n"
                               "Automatic installation is unavailable for this copy or release. "
                               "Follow the release instructions and keep your existing profile.")
                               .arg(updates->available_version(), QCoreApplication::applicationVersion()),
                           QCoreApplication::translate("Fora.Deck", "Open release"))) {
            open_release();
        }
    });
    QObject::connect(updates, &UpdateChecker::installer_ready, widget, [=] {
        QString error;
        if (updates->launch_installer(error)) {
            context.actions.value("quit")->trigger();
        } else {
            updates->cancel();
            update_status->setText(error);
        }
    });
    layout->addStretch(1);
    return widget;
}

class SettingsFilter final : public QLineEdit {
protected:
    void keyPressEvent(QKeyEvent *event) override {
        // Enter should navigate, never activate the dialog's default Save button.
        if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter) {
            emit returnPressed();
            return;
        }
        if (event->key() == Qt::Key_Escape && !text().isEmpty()) {
            clear();
            return;
        }
        QLineEdit::keyPressEvent(event);
    }
};

class SettingsBody final : public QWidget {
public:
    using QWidget::QWidget;
    QScrollArea *navigation = nullptr;
    SettingsFilter *filter = new SettingsFilter;
    int expanded_width = 0;
    int compact_width = 0;
    int content_width = 0;

protected:
    void resizeEvent(QResizeEvent *event) override {
        QWidget::resizeEvent(event);
        const bool compact = width() < expanded_width + content_width;
        const int target = compact ? compact_width : expanded_width;
        if (navigation->minimumWidth() == target)
            return;
        if (compact)
            filter->clear();
        filter->setVisible(!compact);
        for (auto *item : navigation->widget()->findChildren<QPushButton *>())
            item->setText(compact ? QString{} : item->accessibleName());
        navigation->setFixedWidth(target);
    }
};

QVariant control_value(QWidget *control) {
    if (const auto *box = qobject_cast<QCheckBox *>(control))
        return box->isChecked();
    if (const auto *combo = qobject_cast<QComboBox *>(control))
        return combo->currentData();
    if (const auto *slider = qobject_cast<QSlider *>(control))
        return slider->value();
    if (auto *spin = qobject_cast<QSpinBox *>(control)) {
        spin->interpretText();
        return spin->value();
    }
    if (const auto *edit = qobject_cast<QKeySequenceEdit *>(control))
        return edit->keySequence().toString(QKeySequence::PortableText);
    return {};
}

QVariant stored_selection(const QSettings &settings, const QString &key) {
    if (key == "appearance/theme") {
        const auto plugin = settings.value("appearance/plugin_theme").toString();
        if (!plugin.isEmpty())
            return "plugin:" + plugin;
    }
    return settings.value(key);
}

QDialog *settings_dialog(const ui_context &context, QWidget *const parent) {
    auto *service = static_cast<DesktopService *>(context.service);
    auto *hotkey = static_cast<GlobalHotkey *>(context.parameters.value("hotkey").value<QObject *>());
    auto *overlay_hotkey = static_cast<GlobalHotkey *>(context.parameters.value("overlay_hotkey").value<QObject *>());
    auto *dialog = new QDialog(parent);
    dialog->setWindowTitle(QCoreApplication::translate("Fora.Deck", "Fora.Deck settings"));
    prepare_dialog(dialog, context, {980, 700}, {640, 420});
    auto *root = new QVBoxLayout(dialog);
    root->setContentsMargins(14, 14, 14, 12);
    root->setSpacing(12);
    auto *body_widget = new SettingsBody(dialog);
    auto *body = new QHBoxLayout(body_widget);
    body->setContentsMargins(0, 0, 0, 0);
    body->setSpacing(12);
    auto *categories = new QButtonGroup(dialog);
    auto *navigation = new QWidget;
    navigation->setObjectName("settings_categories");
    auto *navigation_layout = new QVBoxLayout(navigation);
    navigation_layout->setContentsMargins(6, 8, 6, 8);
    navigation_layout->setSpacing(4);
    auto *filter = body_widget->filter;
    filter->setObjectName("settings_filter");
    filter->setPlaceholderText(QCoreApplication::translate("Fora.Deck", "Find a setting"));
    filter->setAccessibleName(filter->placeholderText());
    filter->addAction(appearance::icon("search"), QLineEdit::LeadingPosition);
    filter->setClearButtonEnabled(true);
    filter->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    navigation_layout->addWidget(filter);
    auto *no_match = label(QCoreApplication::translate("Fora.Deck", "No matching sections"), "muted");
    navigation_layout->addWidget(no_match);
    no_match->hide();
    QList<QFrame *> dividers;
    auto *pages = new QStackedWidget;
    struct section_info {
        QString name;
        QString id;
        QString icon;
        QString topics;
    };
    const QList<section_info> sections{
        {QCoreApplication::translate("Fora.Deck", "General"), "settings_general", "settings",
         QCoreApplication::translate("Fora.Deck", "Language, startup, tray, launch, memory, CPU, reset")},
        {QCoreApplication::translate("Fora.Deck", "Appearance"), "settings_appearance", "palette",
         QCoreApplication::translate("Fora.Deck", "Theme, colors, text size, animations, quick search")},
        {QCoreApplication::translate("Fora.Deck", "Keyboard shortcuts"), "settings_hotkeys", "keyboard",
         QCoreApplication::translate("Fora.Deck", "Hotkeys, navigation, quick search")},
        {QCoreApplication::translate("Fora.Deck", "Library"), "settings_library", "library",
         QCoreApplication::translate("Fora.Deck", "Apps, folders, discovery, import, export, cleanup")},
        {QCoreApplication::translate("Fora.Deck", "Profile"), "settings_profile", "profile",
         QCoreApplication::translate("Fora.Deck", "Backup, restore, diagnostics")},
        {QCoreApplication::translate("Fora.Deck", "Local data"), "settings_storage", "database",
         QCoreApplication::translate("Fora.Deck", "Disk space, index location, move indexes")},
        {QCoreApplication::translate("Fora.Deck", "File search"), "settings_files", "file",
         QCoreApplication::translate("Fora.Deck",
                                     "Folders, exclusions, recent files, indexing, diagnostics, Fora.Service")},
        {QCoreApplication::translate("Fora.Deck", "Smart search"), "settings_smart_search", "search",
         QCoreApplication::translate("Fora.Deck", "Documents, photos, video, text, voice, models, background load")},
        {QCoreApplication::translate("Fora.Deck", "Update"), "settings_update", "refresh",
         QCoreApplication::translate("Fora.Deck", "Version, channel, downloads, GitHub")},
        {QCoreApplication::translate("Fora.Deck", "Quick help"), "settings_help", "help",
         QCoreApplication::translate("Fora.Deck", "Guide, tour, getting started")},
        {QCoreApplication::translate("Fora.Deck", "About"), "settings_about", "info",
         QCoreApplication::translate("Fora.Deck", "Version, support, licenses")}};
    const auto search_permissions = std::make_shared<QVariantMap>();
    const auto search_page = [](const QString &id) { return id == "settings_files" || id == "settings_smart_search"; };
    const auto load_page = [=](const int index) {
        auto *page = static_cast<QScrollArea *>(pages->widget(index));
        if (page->widget())
            return;
        const auto &id = sections.at(index).id;
        page->setWidget(context.registry->create(id, context, pages));
        if (search_page(id)) {
            scroll_search_form(page->widget());
            if (search_permissions->isEmpty())
                *search_permissions = file_search_setup::permissions(service->settings);
            // Settings pages are created on demand, in either order. Reflect the pending selection.
            auto *mode = pages->findChild<QComboBox *>("file_search_mode");
            auto *contents = pages->findChild<QCheckBox *>("smart_search_enabled");
            if (mode && contents) {
                const auto follow_mode = [mode, contents] {
                    if (contents->property("follows_mode").toBool()) {
                        contents->setChecked(mode->currentData() != "selected");
                        contents->setProperty("follows_mode", true);
                    }
                };
                QObject::connect(mode, &QComboBox::currentIndexChanged, contents, follow_mode);
                follow_mode();
            }
        } else {
            // A lazy page can open after an external edit. Remember both the displayed default and the stored value.
            for (auto *control : page->widget()->findChildren<QWidget *>()) {
                const auto key = control->property("setting_key").toString();
                if (key.isEmpty())
                    continue;
                control->setProperty("initial_selection", control_value(control));
                control->setProperty("stored_selection", stored_selection(service->settings, key));
            }
        }
        if (auto *details = page->findChild<QPlainTextEdit *>("file_index_diagnostics")) {
            // The default focus scroll exposes only the first line of this nested read-only view.
            QObject::connect(qApp, &QApplication::focusChanged, details, [page, details](QWidget *, QWidget *now) {
                if (now != details)
                    return;
                // Expanding the panel schedules a layout pass. Scroll once its new position is known.
                QTimer::singleShot(0, details, [page, details] {
                    if (!details->hasFocus() || !details->isVisible())
                        return;
                    const auto center = details->mapTo(page->widget(), details->rect().center());
                    page->ensureVisible(center.x(), center.y(), 0,
                                        qMin(details->height() / 2 + 6, page->viewport()->height() / 2));
                });
            });
        }
        // Lazy pages join the settings region. Sensitive pages keep host typography and layout.
        if (index != 0) {
            if (auto *presentation = service->findChild<PluginPresentation *>(QString{}, Qt::FindDirectChildrenOnly)) {
                if (id == "settings_profile" || id == "settings_storage" || id == "settings_update")
                    presentation->apply_palette(page);
                else
                    presentation->apply_region("settings", page->widget());
            }
        }
    };
    const auto icon_size = appearance::scaled(*context.settings, 20);
    for (const auto &section : sections) {
        const auto index = pages->count();
        if (section.id == "settings_library" || section.id == "settings_files" || section.id == "settings_update") {
            auto *divider = new QFrame;
            divider->setObjectName("settings_divider");
            divider->setFixedHeight(1);
            navigation_layout->addWidget(divider);
            dividers.append(divider);
        }
        auto *item = new SelectionButton(section.name);
        item->setIcon(appearance::icon(section.icon, item->palette().color(QPalette::ButtonText)));
        item->setProperty("appearance_icon", section.icon);
        item->setIconSize({icon_size, icon_size});
        item->setObjectName(section.id + "_category");
        item->setAccessibleName(section.name);
        item->setAccessibleDescription(section.topics);
        item->setToolTip(section.name + '\n' + section.topics);
        item->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        body_widget->expanded_width =
            qMax(body_widget->expanded_width, item->fontMetrics().horizontalAdvance(section.name) + icon_size + 48);
        categories->addButton(item, index);
        navigation_layout->addWidget(item);
        auto *page = new QScrollArea;
        page->setWidgetResizable(true);
        page->setProperty("rounded_surface", true);
        pages->addWidget(page);
    }
    // Match topics without constructing the pages or reading their settings.
    QObject::connect(filter, &QLineEdit::textChanged, navigation, [=](const QString &text) {
        const auto terms = text.simplified().split(' ', Qt::SkipEmptyParts);
        bool any = false;
        for (auto *item : categories->buttons()) {
            const auto topics = item->accessibleName() + ' ' + item->accessibleDescription();
            const bool match = std::ranges::all_of(
                terms, [&](const QString &term) { return topics.contains(term, Qt::CaseInsensitive); });
            item->setVisible(match);
            any |= match;
        }
        no_match->setVisible(!any);
        for (auto *divider : dividers)
            divider->setVisible(terms.isEmpty());
    });
    QObject::connect(filter, &QLineEdit::returnPressed, navigation, [=] {
        for (auto *item : categories->buttons())
            if (!item->isHidden()) {
                item->click();
                item->setFocus(Qt::TabFocusReason);
                return;
            }
    });
    QObject::connect(categories, &QButtonGroup::idClicked, filter, &QLineEdit::clear);
    load_page(0);
    navigation_layout->addStretch();
    auto *navigation_scroll = scroll(navigation);
    navigation_scroll->setObjectName("settings_navigation");
    body_widget->navigation = navigation_scroll;
    const int scrollbar_width = navigation_scroll->verticalScrollBar()->sizeHint().width();
    body_widget->expanded_width += scrollbar_width;
    body_widget->compact_width = icon_size + scrollbar_width + 44;
    body_widget->content_width = appearance::scaled(*context.settings, 480);
    auto *transition = new PageTransition(pages);
    body->addWidget(navigation_scroll);
    auto *surface = new QFrame;
    surface->setObjectName("settings_surface");
    surface->setProperty("card", true);
    auto *surface_layout = new QVBoxLayout(surface);
    surface_layout->setContentsMargins(6, 6, 6, 6);
    surface_layout->addWidget(transition);
    body->addWidget(surface, 1);
    root->addWidget(body_widget, 1);
    if (auto *presentation = service->findChild<PluginPresentation *>(QString{}, Qt::FindDirectChildrenOnly)) {
        presentation->apply_region("settings", body_widget,
                                   {{"categories", body->itemAt(body->indexOf(navigation_scroll))},
                                    {"pages", body->itemAt(body->indexOf(surface))}},
                                   body);
    }
    // A section can be selected before the dialog has its final viewport size.
    QObject::connect(
        categories, &QButtonGroup::idClicked, navigation_scroll,
        [=] { navigation_scroll->ensureWidgetVisible(categories->checkedButton(), 0, 4); }, Qt::QueuedConnection);
    QObject::connect(categories, &QButtonGroup::idClicked, pages, [=](const int index) {
        if (pages->currentIndex() == index)
            return;
        load_page(index);
        pages->setCurrentIndex(index);
        transition->start();
    });
    categories->button(0)->setChecked(true);
    const auto initial_section = context.parameters.value("settings_section").toString();
    for (qsizetype index = 0; index < sections.size(); ++index)
        if (sections[index].id == initial_section)
            categories->button(static_cast<int>(index))->click();
    auto *error = label("", "error");
    error->setObjectName("settings_error");
    error->hide();
    root->addWidget(error);
    auto show_error = [=](const QString &text) {
        error->setText(text);
        error->setVisible(!text.isEmpty());
    };
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    auto *save = buttons->button(QDialogButtonBox::Save);
    save->setText(QCoreApplication::translate("Fora.Deck", "Save"));
    save->setProperty("primary", true);
    auto *restart = button(QCoreApplication::translate("Fora.Deck", "Restart Fora.Deck"), "primary");
    restart->setObjectName("restart_profile");
    buttons->addButton(restart, QDialogButtonBox::ActionRole);
    QObject::connect(restart, &QPushButton::clicked, service, &DesktopService::restart_application);
    buttons->button(QDialogButtonBox::Cancel)->setText(QCoreApplication::translate("Fora.Deck", "Cancel"));
    buttons->setObjectName("settings_buttons");
    root->addWidget(buttons);
    const auto update_save = [=] {
        save->setVisible(!service->restart_required());
        save->setEnabled(!service->profile_busy() && !service->restart_required());
        restart->setVisible(service->restart_required());
        restart->setEnabled(!service->profile_busy());
    };
    QObject::connect(service, &DesktopService::profile_state_changed, dialog, update_save);
    update_save();
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, dialog, [=] {
        if (service->profile_busy() || service->restart_required()) {
            service->notify(QCoreApplication::translate(
                "Fora.Deck",
                "Settings cannot be saved while a profile operation is running or a restart is required."));
            return;
        }
        if (!search_permissions->isEmpty() &&
            *search_permissions != file_search_setup::permissions(service->settings)) {
            // Quick setup is reachable from the welcome screen and tour without closing Settings.
            // Reload the two linked pages together, keeping unsaved changes in other sections.
            search_permissions->clear();
            for (int index = 0; index < pages->count(); ++index)
                if (search_page(sections.at(index).id))
                    delete static_cast<QScrollArea *>(pages->widget(index))->takeWidget();
            if (search_page(sections.at(pages->currentIndex()).id))
                load_page(pages->currentIndex());
            else if (auto *files = dialog->findChild<QPushButton *>("settings_files_category"))
                files->click();
            show_error(QCoreApplication::translate(
                "Fora.Deck",
                "File search changed in another window. Review the updated search settings and save again."));
            return;
        }
        const auto *contents = dialog->findChild<QCheckBox *>("smart_search_enabled");
        const bool revoking = contents && !contents->isChecked() && !contents->property("follows_mode").toBool();
        const auto approved_volumes = revoking && service->settings.value("content/binding").toString() ==
                                                      profile_settings::profile_identity(service->settings)
                                          ? service->settings.value("content/volumes").toMap()
                                          : QVariantMap{};
        QVariantMap values;
        for (auto *control : dialog->findChildren<QWidget *>()) {
            const auto key = control->property("setting_key").toString();
            if (key.isEmpty())
                continue;
            if (const auto value = control_value(control); value.isValid()) {
                if (const auto initial = control->property("initial_selection"); initial.isValid()) {
                    if (value == initial)
                        continue;
                    const auto current = stored_selection(service->settings, key);
                    if (current != control->property("stored_selection") && current != value) {
                        control->setProperty("stored_selection", current);
                        show_error(QCoreApplication::translate(
                                       "Fora.Deck",
                                       "The setting “%1” changed in another window. Save again to apply your edit.")
                                       .arg(key));
                        return;
                    }
                }
                if (key == "appearance/theme") {
                    const auto selection = value.toString();
                    const bool plugin = selection.startsWith("plugin:");
                    values.insert("appearance/plugin_theme", plugin ? selection.mid(7) : QStringLiteral(""));
                    if (plugin)
                        continue;
                }
                values.insert(key, value);
                continue;
            }
            if (auto *list = qobject_cast<QListWidget *>(control)) {
                if (key == "content/games") {
                    QStringList ids;
                    if (!list->isHidden())
                        for (int i = 0; i < list->count(); ++i)
                            if (list->item(i)->checkState() == Qt::Checked)
                                ids.append(list->item(i)->data(Qt::UserRole).toString());
                    values.insert(key, ids);
                    continue;
                }
                QStringList paths;
                QVariantMap volumes;
                const bool automatic = key == "content/roots" && !values.value("content/limited").toBool();
                for (int i = 0; !automatic && i < list->count(); ++i) {
                    const QFileInfo entry(list->item(i)->text());
                    if (key == "content/roots" && revoking && entry.isAbsolute()) {
                        // Turning analysis off must never require the missing drive or approve its replacement.
                        const auto path = QDir::cleanPath(entry.absoluteFilePath());
                        const auto identity = FileManager::saved_path_identity(path);
                        const auto previous = approved_volumes.value(identity).toString();
                        if (!previous.isEmpty()) {
                            paths.append(path);
                            volumes.insert(identity, previous);
                            continue;
                        }
                    }
                    if (!entry.isAbsolute() || ((key == "files/roots" || key == "content/roots" ||
                                                 key == "files/hidden_recent" || key == "discovery/folders") &&
                                                entry.exists() && !entry.isDir())) {
                        show_error(QCoreApplication::translate("Fora.Deck", "Choose an absolute file or folder path."));
                        return;
                    }
                    const auto canonical = entry.canonicalFilePath();
                    if ((key == "content/roots" || key == "files/roots" || key == "discovery/folders") &&
                        !canonical.isEmpty() &&
                        FileManager::saved_path_identity(entry.absoluteFilePath()) !=
                            FileManager::saved_path_identity(canonical)) {
                        show_error(
                            QCoreApplication::translate("Fora.Deck", "Select the original folder instead of a link."));
                        return;
                    }
                    if (key == "content/roots") {
                        const auto volume = list->item(i)->data(Qt::UserRole).toString();
                        if (volume.isEmpty() || volume != FileManager::content_volume(entry.absoluteFilePath())) {
                            show_error(QCoreApplication::translate(
                                "Fora.Deck",
                                "Folder unavailable or drive changed. Remove the folder and select it again."));
                            return;
                        }
                        volumes.insert(FileManager::saved_path_identity(entry.absoluteFilePath()), volume);
                    }
                    // A temporarily redirected exclusion must still cover its original name after saving.
                    const bool exclusion = key == "files/exclusions" || key == "files/hidden_recent";
                    paths.append(exclusion || canonical.isEmpty() ? QDir::cleanPath(entry.absoluteFilePath())
                                                                  : canonical);
                }
                paths.removeDuplicates();
                if (key == "content/roots")
                    values.insert("content/volumes", volumes);
                values.insert(key, paths);
            }
        }
        // Basic and Full enable content indexing by default, even if Smart search was never opened.
        // Bind that default locally without approving roots carried over from a previous profile.
        const auto mode = FileManager::mode_from_setting(values.value("files/mode").toString());
        if (values.contains("content/roots") || ((mode == file_search_mode::basic || mode == file_search_mode::full) &&
                                                 service->settings.value("content/binding").toString().isEmpty() &&
                                                 service->settings.value("content/roots").toStringList().isEmpty()))
            values.insert("content/binding", profile_settings::profile_identity(service->settings));
        const bool content_folders = !values.value("content/roots").toStringList().isEmpty();
        if (contents && contents->property("follows_mode").toBool() && !content_folders)
            values.remove("content/enabled");
        if (values.value("content/enabled").toBool() && content_folders &&
            service->approved_content_folders().isEmpty() && !service->files->is_enabled() &&
            mode == file_search_mode::off) {
            // A restored profile can retain old filename roots while file search is off.
            if (!values.value("files/roots", service->settings.value("files/roots")).toStringList().isEmpty()) {
                if (auto *files = dialog->findChild<QPushButton *>("settings_files_category"))
                    files->click();
                show_error(QCoreApplication::translate(
                    "Fora.Deck",
                    "Review the previous folders and choose a file search mode before connecting this folder."));
                return;
            }
            values.insert("files/mode", "selected");
        }
        QString shortcut_error;
        if (!service->validate_shortcuts(values, shortcut_error)) {
            show_error(shortcut_error);
            categories->button(2)->click();
            return;
        }
        const auto assign = [](GlobalHotkey *binding) {
            return [binding](const QKeySequence &sequence, QString &error) {
                return !binding || binding->set_sequence(sequence, error);
            };
        };
        const auto result = settings_view::save_changes(
            service->settings, values, {assign(hotkey), assign(overlay_hotkey), desktop_platform::set_autostart});
        if (result.reason != settings_view::failure::none) {
            if (result.reason == settings_view::failure::shortcut) {
                categories->button(2)->click();
                if (auto *shortcut_pages = dialog->findChild<QStackedWidget *>("shortcut_pages"))
                    shortcut_pages->setCurrentIndex(0);
            } else if (result.reason == settings_view::failure::autostart) {
                for (auto *box : dialog->findChildren<QCheckBox *>())
                    if (box->property("setting_key").toString() == "behavior/autostart")
                        box->setChecked(service->settings.value("behavior/autostart", false).toBool());
            }
            show_error(result.message);
            return;
        }
        const bool search_was_off = values.contains("files/mode") && !service->files->is_enabled();
        const bool content_changed =
            std::any_of(values.keyBegin(), values.keyEnd(), [](const auto &key) { return key.startsWith("content/"); });
        if (content_changed || values.contains("files/roots") || values.contains("files/exclusions") ||
            values.contains("files/mode"))
            service->apply_file_settings();
        else if (values.contains("files/hidden_recent"))
            service->files->set_recent_filter(values.value("files/hidden_recent").toStringList(),
                                              service->recent_cutoff());
        emit service->appearance_changed();
        if (search_was_off && service->files->is_enabled())
            service_settings::offer(*service, metadata_service::entry::search, dialog->parentWidget());
        dialog->accept();
    });
    return dialog;
}
}

settings_view::save_result settings_view::save_changes(QSettings &settings, const QVariantMap &changes,
                                                       const platform &system) {
    if (changes.isEmpty())
        return {};
    const auto sequence = [](const QVariant &value) {
        return QKeySequence::fromString(value.toString(), QKeySequence::PortableText);
    };
    const auto global = settings.value("shortcuts/global", desktop_platform::default_global_shortcut());
    const auto overlay = settings.value("shortcuts/overlay", desktop_platform::default_overlay_shortcut());
    const auto next_global = sequence(changes.value("shortcuts/global", global));
    const auto next_overlay = sequence(changes.value("shortcuts/overlay", overlay));
    const bool global_changed = next_global != sequence(global);
    const bool overlay_changed = next_overlay != sequence(overlay);
    const bool hotkeys_changed = global_changed || overlay_changed;
    const bool autostart = settings.value("behavior/autostart", false).toBool();
    const auto next_autostart = changes.value("behavior/autostart", autostart).toBool();
    QStringList errors;
    const auto set_hotkeys = [&](bool restore) {
        const auto assign = [&](const auto &setter, const QKeySequence &value, const QString &name) {
            QString error;
            if (setter(value, error))
                return true;
            errors.append(restore
                              ? QCoreApplication::translate("Fora.Deck", "Could not restore the shortcut for “%1”. %2")
                                    .arg(name, error)
                              : error);
            return false;
        };
        // Release both sides of an exchange without retrying an unchanged, denied portal binding.
        const auto library = QCoreApplication::translate("Fora.Deck", "Show the library");
        const auto search = QCoreApplication::translate("Fora.Deck", "Quick search");
        const bool released_global = !global_changed || assign(system.set_global, {}, library);
        const bool released_overlay = !overlay_changed || assign(system.set_overlay, {}, search);
        if (!restore && (!released_global || !released_overlay))
            return false;
        const bool assigned =
            !global_changed || assign(system.set_global, restore ? sequence(global) : next_global, library);
        return (assigned || restore) &&
               (!overlay_changed || assign(system.set_overlay, restore ? sequence(overlay) : next_overlay, search)) &&
               assigned;
    };
    failure reason;
    QString error;
    if (hotkeys_changed && !set_hotkeys(false)) {
        reason = failure::shortcut;
    } else if (autostart != next_autostart && !system.set_autostart(next_autostart, error)) {
        errors.append(error);
        reason = failure::autostart;
    } else if (!profile_settings::apply_changes(settings, changes)) {
        errors.append(QCoreApplication::translate("Fora.Deck", "Could not save the settings file."));
        if (autostart != next_autostart && !system.set_autostart(autostart, error))
            errors.append(QCoreApplication::translate("Fora.Deck", "Could not restore autostart. %1").arg(error));
        reason = failure::write;
    } else {
        return {};
    }
    if (hotkeys_changed)
        set_hotkeys(true);
    return {reason, errors.join('\n')};
}

void register_settings_views(UiRegistry &registry) {
    registry.add_default("settings", settings_dialog);
    registry.add_default("settings_general", general);
    registry.add_default("settings_appearance", appearance_page);
    registry.add_default("settings_hotkeys", hotkeys);
    registry.add_default("settings_library", library_settings);
    registry.add_default("settings_profile", profile_view);
    registry.add_default("settings_storage", storage_page);
    registry.add_default("settings_files", file_settings);
    registry.add_default("settings_smart_search", smart_search_settings);
    registry.add_default("settings_plugins", plugins);
    registry.add_default("settings_update", update_page);
    registry.add_default("settings_about", about);
    registry.add_default("settings_help", help_page);
}
