#include <algorithm>
#include <memory>
#include <QAbstractButton>
#include <QApplication>
#include <QClipboard>
#include <QCloseEvent>
#include <QDir>
#include <QFileInfo>
#include <QJsonObject>
#include <QLineEdit>
#include <QMenu>
#include <QProgressBar>
#include <QSet>
#include <QStackedWidget>
#include <QStyleHints>
#include <QTabBar>
#include <utility>

#include "ai_service.h"
#include "appearance.h"
#include "ApplicationPaths.h"
#include "Archive.h"
#include "archive_view.h"
#include "attachments.h"
#include "CatalogReview.h"
#include "editors.h"
#include "GithubTokenStore.h"
#include "LibrarySplitter.h"
#include "LibraryViews.h"
#include "localization.h"
#include "MainWindow.h"
#include "NotificationBanner.h"
#include "organizer_view.h"
#include "overview.h"
#include "PluginManager.h"
#include "ProfileView.h"
#include "SearchResults.h"
#include "SettingsView.h"
#include "storage_view.h"
#include "system_monitor.h"
#include "UiHelpers.h"

namespace {
using namespace ui_helpers;

bool shows_applications(const DesktopService &service) {
    const auto section = service.section();
    if (section == "system_monitor") {
        const auto *monitor = service.findChild<SystemMonitor *>(QString{}, Qt::FindDirectChildrenOnly);
        return monitor && monitor->showing_applications();
    }
    return !service.file_search_active() && navigation_section(section) == "library";
}

QVBoxLayout *page_column(QWidget *page, DesktopService &service, const QString &title, QHBoxLayout *heading = nullptr) {
    auto *column = new QWidget;
    auto *outer = new QHBoxLayout(page);
    outer->setContentsMargins(0, 0, 0, 0);
    outer->addWidget(column);
    auto *layout = new QVBoxLayout(column);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(12);
    if (heading) {
        heading->addWidget(label(title, "heading"), 1);
        layout->addLayout(heading);
    } else
        layout->addWidget(label(title, "heading"));
    const auto fit = [column, &service] { column->setMaximumWidth(appearance::scaled(service.settings, 1250)); };
    fit();
    QObject::connect(&service, &DesktopService::appearance_changed, column, fit);
    return layout;
}

class MyFilesTabs final : public QTabBar {
public:
    QSize sizeHint() const override {
        // The selected caption is semibold. Reserve room for it before the user switches tabs.
        return QTabBar::sizeHint() + QSize(fontMetrics().height(), 0);
    }
};

// Keep deep links and the individual page lifetimes, including background jobs, when switching tabs.
class MyFilesPage final : public QWidget {
    const QSettings &settings;
    MyFilesTabs *tabs = new MyFilesTabs;
    int archive_tab = -1;
    QPushButton *add_files;
    QHBoxLayout *heading = new QHBoxLayout;
    QHBoxLayout *toolbar = new QHBoxLayout;
    QStackedWidget *content = new QStackedWidget;
    QHash<QString, QWidget *> pages;
    QStringList icons;

    void fit_icons() {
        const int size = std::clamp(width() / 40, appearance::scaled(settings, 16), appearance::scaled(settings, 20));
        tabs->setIconSize({size, size});
        if (archive_tab < 0)
            return;
        const int room = qMin(width(), appearance::scaled(settings, 1250));
        tabs->setTabText(archive_tab, room < appearance::scaled(settings, 820)
                                          ? QCoreApplication::translate("Fora.Deck", "Backups")
                                          : tabs->tabToolTip(archive_tab));
        // Give the tabs the full row before resorting to scroll arrows.
        const int required = tabs->sizeHint().width() + 8 + toolbar->spacing() + add_files->sizeHint().width();
        auto *target = room < required ? heading : toolbar;
        if (target->indexOf(add_files) < 0) {
            (target == heading ? toolbar : heading)->removeWidget(add_files);
            target->addWidget(add_files);
        }
    }

    void resizeEvent(QResizeEvent *event) override {
        QWidget::resizeEvent(event);
        fit_icons();
    }

    void refresh_icons() {
        const auto colors = PluginPresentation::widget_palette(*tabs);
        for (int i = 0; i < tabs->count(); ++i) {
            const bool active = i == tabs->currentIndex();
            const QColor themed(colors.value(active ? "accentText" : "text").toString());
            const auto color =
                themed.isValid() ? themed : tabs->palette().color(active ? QPalette::Link : QPalette::PlaceholderText);
            const auto state =
                active ? appearance::icon_state::navigation_selected : appearance::icon_state::navigation;
            tabs->setTabIcon(i, appearance::icon(icons.at(i), color, state));
        }
    }

public:
    MyFilesPage(DesktopService &service, QAction *add_items)
        : settings(service.settings), add_files(action_button(add_items, false, {}, true)) {
        const auto title = QCoreApplication::translate("Fora.Deck", "My files");
        auto *layout = page_column(this, service, title, heading);
        toolbar->setSpacing(12);
        auto *strip = new QFrame;
        strip->setObjectName("my_files_sections");
        strip->setProperty("panel", true);
        auto *sections = new QHBoxLayout(strip);
        sections->setContentsMargins(4, 4, 4, 4);
        sections->addWidget(tabs);
        tabs->setObjectName("my_files_tabs");
        tabs->setProperty("section_tabs", true);
        tabs->setAccessibleName(title);
        tabs->setExpanding(true);
        tabs->setDrawBase(false);
        tabs->setUsesScrollButtons(true);
        tabs->setElideMode(Qt::ElideNone);
        const auto add = [this](const QString &id, const QString &caption, const QString &icon) {
            const int index = tabs->addTab(caption);
            tabs->setTabData(index, id);
            tabs->setTabToolTip(index, caption);
            icons.append(icon);
            return index;
        };
        add("files", QCoreApplication::translate("Fora.Deck", "Saved"), "saved_file");
        add("organizer", QCoreApplication::translate("Fora.Deck", "Smart folders"), "folder");
        add("storage", QCoreApplication::translate("Fora.Deck", "Drives"), "drive");
        archive_tab = add("archive", QCoreApplication::translate("Fora.Deck", "Backup and restore"), "archive");
        add_files->setObjectName("saved_files_add");
        // Keep the tab positions and available width stable when leaving Saved.
        auto policy = add_files->sizePolicy();
        policy.setRetainSizeWhenHidden(true);
        add_files->setSizePolicy(policy);
        toolbar->addWidget(strip);
        toolbar->addStretch();
        toolbar->addWidget(add_files);
        layout->addLayout(toolbar);
        layout->addWidget(content, 1);
        if (auto *presentation = service.findChild<PluginPresentation *>()) {
            presentation->apply_region("my_files", layout->parentWidget(),
                                       {{"toolbar", toolbar}, {"entries", layout->itemAt(layout->indexOf(content))}});
            connect(presentation, &PluginPresentation::changed, this, &MyFilesPage::refresh_icons);
        }
        const auto refresh = [this] {
            refresh_icons();
            fit_icons();
        };
        refresh();
        connect(&service, &DesktopService::appearance_changed, this, refresh, Qt::QueuedConnection);
        connect(tabs, &QTabBar::currentChanged, this,
                [this, &service](int index) { service.navigate_from_ui(tabs->tabData(index).toString(), this); });
    }

    void add_page(const QString &section, QWidget *page) {
        pages.insert(section, page);
        content->addWidget(page);
    }

    void select_page(const QString &section) {
        const QSignalBlocker blocker(tabs);
        for (int i = 0; i < tabs->count(); ++i)
            if (tabs->tabData(i) == section)
                tabs->setCurrentIndex(i);
        add_files->setVisible(section == "files");
        refresh_icons();
        content->setCurrentWidget(pages.value(section));
    }
};

// Build controls only for the open page. The presentation retains values between visits.
class PluginPageView final : public QScrollArea {
    quint64 revision = 0;
    int font_size = 0;

public:
    PluginPageView() { setWidgetResizable(true); }

    void clear() {
        // A native handler may replace its own page inside a control's signal.
        if (auto *old = takeWidget()) {
            revision = 0;
            old->hide();
            old->setParent(this);
            old->setEnabled(false);
            old->deleteLater();
        }
    }

    void display(PluginPresentation &presentation, const PluginPresentation::Page &page) {
        if (revision == page.revision && font_size == qApp->font().pixelSize())
            return;
        clear();
        auto *content = presentation.create_panel(page.plugin, viewport(), page.id);
        if (!content)
            return;
        revision = page.revision;
        font_size = qApp->font().pixelSize();
        setWidget(content);
        content->setAutoFillBackground(false);
    }
};

QWidget *shell(const ui_context &context, QWidget *const parent) {
    auto *service = static_cast<DesktopService *>(context.service);
    auto *widget = new QFrame(parent);
    widget->setObjectName("shell");
    auto *root = new QHBoxLayout(widget);
    root->setContentsMargins(16, 8, 16, 16);
    root->setSpacing(0);
    auto *toggle = button({}, "quiet", "list");
    toggle->setObjectName("navigation_toggle");
    toggle->setProperty("icon_only", true);
    toggle->setCheckable(true);
    toggle->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Navigation"));
    toggle->setToolTip(toggle->accessibleName());
    QObject::connect(toggle, &QPushButton::toggled, toggle, [toggle](bool open) {
        const auto icon = open ? QStringLiteral("x") : QStringLiteral("list");
        toggle->setProperty("appearance_icon", icon);
        toggle->setIcon(appearance::icon(icon, toggle->palette().color(QPalette::PlaceholderText)));
        toggle->setToolTip(open ? QCoreApplication::translate("Fora.Deck", "Back") : toggle->accessibleName());
    });
    toggle->hide();
    root->addWidget(toggle, 0, Qt::AlignTop);
    const auto close_navigation = [toggle] { toggle->setChecked(false); };
    QObject::connect(service, &DesktopService::navigation_changed, toggle, close_navigation);
    QObject::connect(context.actions.value("focus_search"), &QAction::triggered, toggle, close_navigation);
    auto *navigation = context.registry->create("navigation", context, widget);
    auto *center = new QFrame(widget);
    center->setObjectName("library_workspace");
    auto *body = new QVBoxLayout(center);
    body->setContentsMargins(16, 16, 16, 12);
    body->setSpacing(0);
    auto *search_bar = context.registry->create("search_bar", context, center);
    body->addWidget(search_bar);
    auto *search_gap = new QSpacerItem(0, 20, QSizePolicy::Minimum, QSizePolicy::Fixed);
    body->addSpacerItem(search_gap);
    // Attach the containers before populating them so each child inherits the final style only once.
    auto *splitter = new LibrarySplitter(*context.settings, *toggle, navigation, center, widget, [service] {
        return !service->profile_busy() && !service->restart_required();
    });
    root->addWidget(splitter);
    auto *pages = new QStackedWidget;
    auto *transition = new PageTransition(pages);
    body->addWidget(transition, 1);
    const int library = pages->addWidget(context.registry->create("library", context, pages));
    const int search_results = pages->addWidget(context.registry->create("file_workspace", context, pages));
    auto *files = new MyFilesPage(*service, context.actions.value("add_items"));
    pages->addWidget(files);
    files->add_page("files", context.registry->create("my_files", context, files));
    auto *workspaces = new QWidget;
    pages->addWidget(workspaces);
    auto *projects = page_column(workspaces, *service, QCoreApplication::translate("Workspaces", "Workspaces"));
    projects->addWidget(context.registry->create("workspaces", context, workspaces), 1);
    auto *plugin_manager = context.window->findChild<PluginManager *>(QString{}, Qt::FindDirectChildrenOnly);
    auto *presentation = service->findChild<PluginPresentation *>(QString{}, Qt::FindDirectChildrenOnly);
    PluginPageView *plugin_page = nullptr;
    int plugins_index = -1;
    if (plugin_manager) {
        auto *plugins = scroll(plugin_manager->create_page(pages));
        plugins_index = pages->addWidget(plugins);
        plugin_page = new PluginPageView;
        pages->addWidget(plugin_page);
    }
    // Build the larger tools on first use. Monitoring itself belongs to the service and stays independent.
    using page_factory = std::function<QWidget *(DesktopService &, QWidget *)>;
    const QHash<QString, page_factory> tools{{"archive", archive_view},
                                             {"overview", overview},
                                             {"storage", storage_view},
                                             {"organizer", organizer_view},
                                             {"system_monitor", [&context](DesktopService &owner, QWidget *parent) {
                                                  return SystemMonitor::for_service(owner).create_page(parent,
                                                                                                       &context);
                                              }}};
    const auto tool_page = [=](const QString &section) {
        const auto id = "tool_page_" + section;
        const bool file_tool = navigation_section(section) == "files";
        auto *page =
            file_tool ? files->findChild<QWidget *>(id) : pages->findChild<QWidget *>(id, Qt::FindDirectChildrenOnly);
        if (!page) {
            page = tools.value(section)(*service, pages);
            page->setObjectName(id);
            if (file_tool)
                files->add_page(section, page);
            else
                pages->addWidget(page);
            if (presentation)
                presentation->apply_palette(page);
        }
        return file_tool ? pages->indexOf(files) : pages->indexOf(page);
    };
    // Reconnect reminders also work before the user visits Backup and restore.
    if (archive::reconnect_reminder(service->settings).enabled())
        tool_page("archive");
    auto *notice = new NotificationBanner(*context.settings, 20);
    QObject::connect(service, &DesktopService::appearance_changed, notice, &NotificationBanner::refresh_appearance);
    body->addWidget(notice);
    const auto shown = std::make_shared<DiscoveryInbox::notification>();
    const auto show_notice = [=](const QString &text) {
        *shown = {};
        notice->show_message(text);
    };
    QObject::connect(service, &DesktopService::message, notice, show_notice);
    QObject::connect(service, &DesktopService::discovery_inbox_changed, notice, [=] {
        if (shown->pending && shown->pending != service->discovery_inbox_size())
            notice->dismiss();
    });
    QObject::connect(service, &DesktopService::undo_removal_changed, notice, [=] {
        if (shown->undo && !shown->pending)
            notice->dismiss();
    });
    QObject::connect(
        service, &DesktopService::discovery_notice, notice, [=](qsizetype pending, qsizetype updated, bool undo) {
            *shown = {pending, updated, undo};
            auto applied = updated
                               ? QCoreApplication::translate("Fora.Deck", "Library entries updated: %1").arg(updated)
                               : QString{};
            if (undo && !pending) {
                notice->activated = [=] {
                    notice->dismiss();
                    if (service->can_undo_removal())
                        service->undo_removal();
                };
                notice->show_message(QCoreApplication::translate("Fora.Deck", "Applications removed from the library."),
                                     applied, QCoreApplication::translate("Fora.Deck", "Undo"));
                return;
            }
            if (!pending) {
                notice->show_message(applied);
                return;
            }
            if (undo) {
                if (!applied.isEmpty())
                    applied += '\n';
                applied += QCoreApplication::translate(
                    "Fora.Deck", "To restore removed entries, choose Undo removal in Library actions.");
            }
            notice->activated = [=] {
                notice->dismiss();
                service->review_discovery_inbox();
            };
            const auto title = service->discovery_has_removals()
                                   ? QCoreApplication::translate("Fora.Deck", "Application changes: %1")
                                   : QCoreApplication::translate("Fora.Deck", "New applications: %1");
            notice->show_message(title.arg(pending), applied,
                                 QCoreApplication::translate("Fora.Deck", "Review changes"));
        });
    QObject::connect(service, &DesktopService::saved_files_notice, notice, [=](const QString &text, bool link) {
        *shown = {};
        notice->activated = [=] { service->navigate("files"); };
        notice->show_message(text, {}, link ? QCoreApplication::translate("Fora.Deck", "My files") : QString{});
    });
    QObject::connect(service, &DesktopService::scenario_changed, notice, show_notice);
    auto *update_notice = new NotificationBanner(*context.settings, 20);
    body->addWidget(update_notice);
    QObject::connect(service, &DesktopService::appearance_changed, update_notice,
                     &NotificationBanner::refresh_appearance);
    QObject::connect(&service->updates, &UpdateChecker::check_started, update_notice, [=] {
        update_notice->show_message(QCoreApplication::translate("Fora.Deck", "Checking for updates…"), {}, {}, false);
    });
    QObject::connect(&service->updates, &UpdateChecker::update_available, update_notice, [=] {
        update_notice->show_message(
            QCoreApplication::translate("Fora.Deck", "New version available: %1")
                .arg(service->updates.available_version()),
            QCoreApplication::translate("Fora.Deck", "Current version: %1").arg(QCoreApplication::applicationVersion()),
            QCoreApplication::translate("Fora.Deck", "Open update settings"));
    });
    QObject::connect(&service->updates, &UpdateChecker::up_to_date, update_notice, [=](const bool releases_exist) {
        update_notice->show_message(
            releases_exist
                ? QCoreApplication::translate("Fora.Deck", "You are using the latest available version.")
                : QCoreApplication::translate("Fora.Deck", "No releases with a supported version were found."),
            QCoreApplication::translate("Fora.Deck", "Current version: %1")
                .arg(QCoreApplication::applicationVersion()));
    });
    QObject::connect(&service->updates, &UpdateChecker::failed, update_notice,
                     [=](const QString &) { update_notice->hide(); });
    QObject::connect(&service->updates, &UpdateChecker::check_cancelled, update_notice, [=] {
        update_notice->show_message(QCoreApplication::translate("Fora.Deck", "Update cancelled."));
    });
    QObject::connect(&service->updates, &UpdateChecker::channel_changed, update_notice, &QWidget::hide);
    update_notice->activated = [=] { context.actions.value("update_settings")->trigger(); };
    splitter->set_details(context.registry->create("details", context, widget));
    if (presentation)
        presentation->apply_region(
            "shell", widget,
            {{"search", body->itemAt(body->indexOf(search_bar))}, {"pages", body->itemAt(body->indexOf(transition))}},
            body);
    const auto show_section = [=] {
        const auto section = service->section();
        const auto group = navigation_section(section);
        const bool show_search = group == "library";
        if (search_bar->isHidden() == show_search) {
            search_gap->changeSize(0, show_search ? 20 : 0, QSizePolicy::Minimum, QSizePolicy::Fixed);
            search_bar->setVisible(show_search);
        }
        if (plugin_page && section.startsWith("plugin:")) {
            const auto available = presentation->pages();
            const auto page = available.constFind(section);
            if (page == available.constEnd()) {
                service->navigate("plugins");
                return;
            }
            if (pages->currentWidget() == plugin_page) {
                plugin_page->display(*presentation, *page);
            } else {
                transition->transition_to(
                    [&] {
                        plugin_page->display(*presentation, *page);
                        pages->setCurrentWidget(plugin_page);
                    },
                    0, true);
            }
            return;
        }
        const int next = service->file_search_active()         ? search_results
                         : tools.contains(section)             ? tool_page(section)
                         : section == "plugins" && plugin_page ? plugins_index
                         : group == "files"                    ? pages->indexOf(files)
                         : group == "workspaces"               ? pages->indexOf(workspaces)
                                                               : library;
        if (group == "files")
            files->select_page(section);
        if (next == pages->currentIndex())
            return;
        const int direction = next == search_results ? 1 : pages->currentIndex() == search_results ? -1 : 0;
        transition->transition_to(
            [=] {
                pages->setCurrentIndex(next);
                if (plugin_page)
                    plugin_page->clear();
            },
            direction, next == search_results);
    };
    QObject::connect(service, &DesktopService::navigation_changed, widget, show_section);
    // The main window installs the new application font later in the same signal delivery.
    QObject::connect(service, &DesktopService::appearance_changed, widget, show_section, Qt::QueuedConnection);
    if (presentation)
        QObject::connect(presentation, &PluginPresentation::pages_changed, widget, show_section);
    return widget;
}
}

MainWindow::MainWindow(DesktopService &service)
    : service(service), hotkey("library", this), overlay_hotkey("quick_search", this), tray(this) {
    if (!service.settings.contains("shortcuts/overlay")) {
        // The previous default now belongs to quick search; preserve other user assignments.
        if (service.settings.value("shortcuts/global").toString() == "Ctrl+Alt+Space")
            service.settings.setValue("shortcuts/global", desktop_platform::default_global_shortcut());
        service.settings.setValue("shortcuts/overlay", desktop_platform::default_overlay_shortcut());
    }
    connect(service.files, &FileManager::configuration_changed, this, [this] {
        refresh_actions();
        update_layout();
    });
    setWindowTitle(QGuiApplication::applicationDisplayName());
    qApp->setWindowIcon(appearance::logo());
    setWindowIcon(appearance::logo());
    const auto available = screen()->availableGeometry().size() - QSize(32, 64);
    setMinimumSize(QSize(960, 640).boundedTo(available));
    resize(QSize(1280, 800).boundedTo(available));
    context.service = &service;
    context.catalog = &service.model;
    context.filtered_catalog = &service.filter;
    context.settings = &service.settings;
    context.registry = &registry;
    context.window = this;
    context.parameters.insert("hotkey", QVariant::fromValue(static_cast<QObject *>(&hotkey)));
    context.parameters.insert("overlay_hotkey", QVariant::fromValue(static_cast<QObject *>(&overlay_hotkey)));
    register_editors(registry);
    setAcceptDrops(true);
    connect(&service, &DesktopService::catalog_preview_ready, this, [this] {
        catalog_review_pending = true;
        offer_catalog_review();
    });
    register_library_views(registry);
    register_settings_views(registry);
    registry.add_default("ai_dialog", AiService::dialog);
    registry.add_default("shell", shell);
    create_actions();
    plugin_manager = std::make_unique<PluginManager>(service, *this, true);
    new AiService(service, *this);
    connect(service.findChild<PluginPresentation *>(), &PluginPresentation::changed, this, [this] {
        apply_theme_images();
        refresh_actions();
    });
    appearance::apply(service.settings);
    // Components created below read the global motion setting from their appearance_changed slots.
    connect(&service, &DesktopService::appearance_changed, this, [this] { appearance::apply(this->service.settings); });
    overlay = std::make_unique<SearchOverlay>(service);
    setCentralWidget(registry.create("shell", context, this));
    auto &monitor = SystemMonitor::for_service(service);
    connect(&monitor, &SystemMonitor::applications_changed, this, &MainWindow::update_layout);
    connect(&monitor, &SystemMonitor::applications_changed, this, &MainWindow::refresh_actions);
    auto *tray_menu = new QMenu(this);
    auto *show_action = tray_menu->addAction(QCoreApplication::translate("Fora.Deck", "Open Fora.Deck"));
    connect(show_action, &QAction::triggered, this, &MainWindow::show_library);
    tray_menu->addAction(context.actions.value("settings"));
    tray_menu->addAction(context.actions.value("system_monitor"));
    tray_menu->addAction(context.actions.value("ai_settings"));
    if (!findChild<QWidget *>("plugins_page"))
        tray_menu->addAction(context.actions.value("plugins"));
    tray_menu->addSeparator();
    tray_menu->addAction(context.actions.value("quit"));
    tray.setIcon(windowIcon());
    tray.setToolTip(QGuiApplication::applicationDisplayName());
    tray.setContextMenu(tray_menu);
    if (QSystemTrayIcon::isSystemTrayAvailable())
        tray.show();
    connect(&tray, &QSystemTrayIcon::activated, this, [this](const QSystemTrayIcon::ActivationReason reason) {
        if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick)
            show_library();
    });
    connect(&hotkey, &GlobalHotkey::registration_failed, &service, &DesktopService::notify);
    connect(&overlay_hotkey, &GlobalHotkey::registration_failed, &service, &DesktopService::notify);
    connect(&hotkey, &GlobalHotkey::activated, this, &MainWindow::show_library);
    connect(&overlay_hotkey, &GlobalHotkey::activated, this, [this] {
        if (startup_theme_pending)
            show_requested(true, qgetenv("XDG_ACTIVATION_TOKEN"));
        else
            overlay->toggle();
    });
    connect(overlay.get(), &SearchOverlay::open_library, this,
            [this](const QString &query, const image_sample &sample) {
                show_library();
                this->service.navigate("library");
                if (auto *view = findChild<SearchResults *>("file_list"); view && this->service.file_search_active())
                    view->set_file_query(query, sample);
                else if (auto *search = findChild<QLineEdit *>("search_input"))
                    search->setText(query);
            });
    connect(overlay.get(), &SearchOverlay::open_monitor, context.actions.value("system_monitor"), &QAction::trigger);
    connect(overlay.get(), &SearchOverlay::open_workspaces, this, [this] {
        show_library();
        this->service.navigate("workspaces");
    });
    connect(&service, &DesktopService::selection_changed, this, &MainWindow::refresh_actions);
    connect(&service, &DesktopService::selection_changed, this, &MainWindow::update_layout);
    connect(&service, &DesktopService::file_selection_changed, this, &MainWindow::update_layout);
    connect(&service, &DesktopService::file_selection_changed, this, &MainWindow::refresh_actions);
    connect(&service, &DesktopService::catalog_changed, this, &MainWindow::refresh_actions);
    connect(&service, &DesktopService::profile_state_changed, this, &MainWindow::refresh_actions);
    connect(&service, &DesktopService::catalog_write_finished, this, [this](bool success) {
        if (!quitting)
            return;
        if (!success) {
            quitting = false;
            if (!isVisible() || isMinimized())
                showNormal();
            raise();
            activateWindow();
        } else if (!this->service.saving_catalog()) {
            close();
        }
    });
    connect(&service, &DesktopService::catalog_changed, this, &MainWindow::offer_tutorial);
    connect(&service, &DesktopService::profile_state_changed, this, &MainWindow::offer_tutorial);
    connect(&service, &DesktopService::discovery_changed, this, &MainWindow::refresh_actions);
    connect(&service, &DesktopService::discovery_progress_changed, this, &MainWindow::refresh_actions);
    connect(&service, &DesktopService::navigation_changed, this, &MainWindow::update_layout);
    connect(&service, &DesktopService::navigation_changed, this, &MainWindow::refresh_actions);
    connect(&service, &DesktopService::navigation_changed, this, &MainWindow::offer_catalog_review,
            Qt::QueuedConnection);
    connect(&service, &DesktopService::appearance_changed, this, &MainWindow::apply_settings);
    connect(qApp->styleHints(), &QStyleHints::colorSchemeChanged, this, [this] {
        if (this->service.settings.value("appearance/theme").toString() == "system")
            emit this->service.appearance_changed();
    });
    connect(&service, &DesktopService::launch_succeeded, this, [this] {
        const auto behavior = this->service.settings.value("behavior/after_launch", "keep").toString();
        if (behavior == "minimize")
            showMinimized();
        // The old hide-to-tray preference now keeps the library available in the taskbar.
        else if (isVisible() && !isMinimized())
            lower();
    });
    if (!restoreGeometry(service.settings.value("window/geometry").toByteArray()))
        resize(QSize(1280, 800).boundedTo(available));
    apply_settings();
    apply_theme_images();
    refresh_actions();
    update_layout();
}

MainWindow::~MainWindow() {
    // Stop theme updates before destroying the widgets.
    disconnect(service.findChild<PluginPresentation *>(), nullptr, this, nullptr);
    delete takeCentralWidget();
    for (auto *dialog : findChildren<QDialog *>(QString{}, Qt::FindDirectChildrenOnly))
        delete dialog;
    appearance::set_icon_theme({});
    qApp->setWindowIcon(appearance::logo());
}

void MainWindow::create_actions() {
    auto add = [this](const QString &id, const QString &title, const QString &icon, const auto &callback) {
        auto *action = new QAction(appearance::icon(icon), title, this);
        action->setObjectName(id);
        action->setProperty("appearance_icon", icon);
        context.actions.insert(id, action);
        addAction(action);
        connect(action, &QAction::triggered, this, callback);
        return action;
    };
    add("launch", QCoreApplication::translate("Fora.Deck", "Launch"), "play", [this] {
        if (service.selection())
            service.launch(service.selection());
    });
    add("switch_to_window", QCoreApplication::translate("Fora.Deck", "Switch to window"), "app", [this] {
        if (service.selection())
            service.request_launch_mode(service.selection(), Application::launch_mode::activate_only);
    });
    add("new_instance", QCoreApplication::translate("Fora.Deck", "New instance"), "new_instance", [this] {
        if (service.selection())
            service.launch(service.selection(), true);
    });
    add("terminate", QCoreApplication::translate("Fora.Deck", "Terminate"), "stop",
        [this] { confirm_application_termination(service, service.selection(), this); });
    add("focus_search", QCoreApplication::translate("Fora.Deck", "Search"), "search", [] {});
    add("system_monitor", QCoreApplication::translate("SystemMonitor", "Running"), "activity", [this] {
        service.navigate("system_monitor");
        show_library();
    });
    add("ai_settings", AiService::tr("Artificial intelligence"), "ai", [this] {
        if (!isVisible() || isMinimized())
            show_library();
        open_dialog("ai_dialog", context);
    });
    add("settings", QCoreApplication::translate("Fora.Deck", "Settings"), "settings", [this] {
        if (!isVisible())
            show_library();
        open_dialog("settings", context);
    });
    add("plugins", QCoreApplication::translate("Fora.Deck", "Plugins"), "plugin", [this] {
        if (findChild<QWidget *>("plugins_page")) {
            show_library();
            service.navigate("plugins");
            return;
        }
        auto *dialog = registry.create("settings_plugins", context, this);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->show();
    });
    const auto open_settings_section = [this](const QString &section) {
        if (!isVisible() || isMinimized())
            show_library();
        auto section_context = context;
        section_context.parameters.insert("settings_section", section);
        if (auto *existing = findChild<QWidget *>("settings", Qt::FindDirectChildrenOnly))
            if (auto *category = existing->findChild<QAbstractButton *>(section + "_category"))
                category->click();
        open_dialog("settings", section_context);
    };
    add("update_settings", QCoreApplication::translate("Fora.Deck", "Update"), "refresh",
        [open_settings_section] { open_settings_section("settings_update"); });
    connect(&service, &DesktopService::smart_search_settings_requested, this, [this, open_settings_section] {
        if (overlay)
            overlay->hide();
        open_settings_section("settings_smart_search");
    });
    connect(&service, &DesktopService::duplicate_check_requested, this, [this] {
        if (overlay)
            overlay->hide();
        if (!isVisible() || isMinimized())
            show_library();
        service.navigate("archive");
        // Never interrupt an existing comparison or start reading a folder on the user's behalf.
        if (auto *choice = findChild<QPushButton *>("archive_task_duplicates"); choice && choice->isVisible())
            choice->click();
    });
    add("add_application", QCoreApplication::translate("Fora.Deck", "Add application"), "add",
        [this] { open_dialog("application_editor", context); });
    add("add_items", QCoreApplication::translate("Fora.Deck", "Add"), "add", [this] { open_add_items(); });
    add("welcome", QCoreApplication::translate("Fora.Deck", "Open welcome screen"), "app", [this] { show_welcome(); });
    add("tutorial", QCoreApplication::translate("Fora.Deck", "Take a quick tour"), "help", [this] { show_tutorial(); });
    add("edit_application", QCoreApplication::translate("Fora.Deck", "Edit"), "edit", [this] {
        if (const auto *record = service.selected()) {
            auto edit_context = context;
            edit_context.parameters.insert("record", QVariant::fromValue(*record));
            open_dialog("application_editor", edit_context);
        }
    });
    add("remove_application", QCoreApplication::translate("Fora.Deck", "Remove from library"), "trash", [this] {
        const auto *record = service.selected();
        if (!record)
            return;
        const auto ids = service.selections().isEmpty() ? QVector<qint64>{record->id} : service.selections();
        const QSet<qint64> targets(ids.cbegin(), ids.cend());
        const bool linked = std::ranges::any_of(service.catalog().scenarios, [&](const auto &sequence) {
            return std::ranges::any_of(sequence.steps,
                                       [&](const auto &step) { return targets.contains(step.application_id); });
        });
        const auto prompt =
            linked ? QCoreApplication::translate("Fora.Deck",
                                                 "Remove %1 applications from the library? Application files will be "
                                                 "kept. Linked scenario steps will be removed; Undo can restore them.")
                   : QCoreApplication::translate(
                         "Fora.Deck", "Remove %1 applications from the library? Application files will be kept.");
        if (confirm(this, QCoreApplication::translate("Fora.Deck", "Remove application"), prompt.arg(ids.size())))
            service.remove_applications(ids);
    });
    context.actions.value("remove_application")
        ->setToolTip(QCoreApplication::translate(
            "Fora.Deck", "Remove the selected application from the library. Application files will be kept."));
    add("favorite", QCoreApplication::translate("Fora.Deck", "Add to favorites"), "favorite", [this] {
        auto *action = context.actions.value("favorite");
        action->setProperty("favorite_request_id", {});
        if (const auto *record = service.selected())
            action->setProperty("favorite_request_id",
                                QVariant::fromValue(service.set_application_favorite(record->id, !record->favorite)));
    });
    add("open_folder", QCoreApplication::translate("Fora.Deck", "Open folder"), "folder",
        [this] { service.open_folder(service.selection()); });
    add("copy_path", QCoreApplication::translate("Fora.Deck", "Copy path"), "copy", [this] {
        if (const auto *record = service.selected()) {
            const auto path = Application::application_path(*record);
            const bool local_path =
                Application::file_target(*record) || (Application::target_kind(*record) == "steam" && !path.isEmpty());
            QApplication::clipboard()->setText(local_path ? QDir::toNativeSeparators(path) : record->path);
        }
    });
    add("copy_arguments", QCoreApplication::translate("Fora.Deck", "Copy arguments"), "copy", [this] {
        if (const auto *record = service.selected())
            QApplication::clipboard()->setText(record->arguments);
    });
    add("bulk_edit", QCoreApplication::translate("Fora.Deck", "Tags"), "tag",
        [this] { show_application_tags(context); });
    add("undo_removal", QCoreApplication::translate("Fora.Deck", "Undo removal"), "undo",
        [this] { service.undo_removal(); });
    connect(&service, &DesktopService::undo_removal_changed, this, &MainWindow::refresh_actions);
    connect(&service, &DesktopService::selections_changed, this, &MainWindow::refresh_actions);
    for (const auto &id : {"launch", "new_instance", "open_folder", "copy_path", "remove_application"})
        context.actions.value(id)->setAutoRepeat(false);
    add("refresh_availability", QCoreApplication::translate("Fora.Deck", "Refresh availability"), "refresh",
        [this] { service.refresh_availability(); });
    add("library_health", QCoreApplication::translate("Fora.Deck", "Library health"), "info",
        [this] { show_library_health(context); });
    add("discover", QCoreApplication::translate("Fora.Deck", "Find installed applications"), "scan", [this] {
        if (service.is_discovering())
            service.cancel_discovery();
        else
            service.discover();
    });
    add("add_tag", QCoreApplication::translate("Fora.Deck", "Add tag"), "add",
        [this] { open_dialog("tag_editor", context); });
    add("details", QCoreApplication::translate("Fora.Deck", "Details"), "app",
        [this] { open_dialog("details_dialog", context); });
    add("quit", QCoreApplication::translate("Fora.Deck", "Quit"), "x", [this] {
        quitting = true;
        close();
    });
    auto *escape = new QAction(this);
    escape->setShortcut(QKeySequence(Qt::Key_Escape));
    addAction(escape);
    connect(escape, &QAction::triggered, this, [this] {
        if (auto *toggle = findChild<QPushButton *>("navigation_toggle"); toggle && toggle->isChecked()) {
            toggle->setChecked(false);
            return;
        }
        auto *search = service.section() == "system_monitor" ? SystemMonitor::for_service(service).visible_filter()
                                                             : findChild<QLineEdit *>("search_input");
        if (search)
            search->clear();
    });
}

void MainWindow::refresh_actions() {
    const auto *record = service.selected();
    const bool applications_visible = shows_applications(service);
    const bool profile_available = !service.profile_busy() && !service.restart_required();
    for (const auto &id : {"launch", "new_instance", "terminate", "edit_application", "remove_application", "favorite",
                           "open_folder", "copy_path", "copy_arguments", "details"})
        context.actions.value(id)->setEnabled(profile_available && applications_visible && record != nullptr);
    if (service.file_search_active() || service.section() == "files")
        context.actions.value("details")->setEnabled(profile_available && !service.selected_file().isEmpty());
    auto *terminate = context.actions.value("terminate");
    terminate->setVisible(applications_visible && record && record->running);
    terminate->setEnabled(terminate->isEnabled() && record && record->running);
    const bool folder_supported =
        record && (Application::file_target(*record) || !record->installation_directory.isEmpty());
    auto *open_folder = context.actions.value("open_folder");
    open_folder->setEnabled(open_folder->isEnabled() && folder_supported);
    const bool local_path =
        record && (Application::file_target(*record) ||
                   (Application::target_kind(*record) == "steam" && !Application::application_path(*record).isEmpty()));
    context.actions.value("copy_path")
        ->setText(!record || local_path ? QCoreApplication::translate("Fora.Deck", "Copy path")
                                        : QCoreApplication::translate("Fora.Deck", "Copy launch target"));
    context.actions.value("launch")->setEnabled(context.actions.value("launch")->isEnabled() && record &&
                                                record->available);
    auto *new_instance = context.actions.value("new_instance");
    const bool can_start = profile_available && record && record->available && record->new_instance_error.isEmpty();
    new_instance->setEnabled(can_start && applications_visible);
    new_instance->setText(QCoreApplication::translate("Fora.Deck", "Request new instance"));
    new_instance->setToolTip(
        record && !record->new_instance_error.isEmpty()
            ? record->new_instance_error
            : QCoreApplication::translate(
                  "Fora.Deck", "Runs the launch command directly. The application may reuse an existing window."));
    context.actions.value("add_application")->setEnabled(profile_available && service.is_ready());
    context.actions.value("add_items")->setEnabled(can_add_items());
    context.actions.value("refresh_availability")->setEnabled(profile_available && service.is_ready());
    context.actions.value("bulk_edit")
        ->setEnabled(profile_available && service.is_ready() && applications_visible &&
                     !service.selections().isEmpty());
    context.actions.value("undo_removal")
        ->setEnabled(profile_available && service.can_undo_removal() && !service.is_scenario_active());
    context.actions.value("add_tag")->setEnabled(profile_available && service.is_ready());
    context.actions.value("discover")
        ->setEnabled(profile_available && service.is_ready() &&
                     (!service.is_discovering() || service.can_cancel_discovery()));
    context.actions.value("discover")
        ->setText(service.is_discovering() ? QCoreApplication::translate("Fora.Deck", "Cancel discovery")
                                           : QCoreApplication::translate("Fora.Deck", "Find installed applications"));
    context.actions.value("discover")->setIcon(appearance::icon(service.is_discovering() ? "stop" : "scan"));
    auto *activate = context.actions.value("switch_to_window");
    const bool can_activate = applications_visible && record && record->running &&
                              !Application::process_path(*record).isEmpty() &&
                              desktop_platform::window_activation_supported();
    activate->setVisible(can_activate);
    activate->setEnabled(can_activate && profile_available);
    context.actions.value("favorite")
        ->setText(record && record->favorite ? QCoreApplication::translate("Fora.Deck", "Remove from favorites")
                                             : QCoreApplication::translate("Fora.Deck", "Add to favorites"));
    const bool favorite = record && record->favorite;
    auto color = palette().color(favorite ? QPalette::Link : QPalette::PlaceholderText);
    if (favorite) {
        if (const auto *presentation = service.findChild<PluginPresentation *>()) {
            const auto custom_color = presentation->favorite_color();
            if (custom_color.isValid())
                color = custom_color;
        }
    }
    context.actions.value("favorite")->setIcon(appearance::icon(favorite ? "favorite_filled" : "favorite", color));
}

void MainWindow::refresh_icons() {
    const auto icons = service.findChild<PluginPresentation *>()->image_theme().value("icons").toObject();
    const QColor icon_color(icons.value("color").toString());
    for (auto *action : findChildren<QAction *>())
        if (const auto icon_name = action->property("appearance_icon").toString(); !icon_name.isEmpty()) {
            const auto *owner = qobject_cast<QWidget *>(action->parent());
            if (PluginPresentation::protected_subtree(owner))
                action->setIcon(appearance::icon(icon_name, owner->palette().color(QPalette::PlaceholderText),
                                                 appearance::icon_state::builtin));
            else
                action->setIcon(appearance::icon(icon_name));
        }
    for (auto *control : findChildren<QAbstractButton *>()) {
        const auto icon_name = control->property("appearance_icon").toString();
        if (!icon_name.isEmpty()) {
            const auto primary = control->property("primary").toBool();
            if (PluginPresentation::protected_subtree(control)) {
                const auto color = primary ? QColor("#181A1D") : control->palette().color(QPalette::PlaceholderText);
                control->setIcon(appearance::icon(icon_name, color, appearance::icon_state::builtin));
                continue;
            }
            const auto palette = PluginPresentation::widget_palette(*control);
            const QColor themed(palette.value(primary ? "accentText" : "text").toString());
            const auto color = themed.isValid() && (!primary && icon_color.isValid()) ? icon_color
                               : themed.isValid()                                     ? themed
                               : primary                                              ? QColor("#181A1D")
                                         : control->palette().color(QPalette::PlaceholderText);
            control->setIcon(appearance::icon(icon_name, color));
        }
    }
    PluginPresentation::refresh_accent_icons(this);
}

void MainWindow::apply_theme_images() {
    const auto theme = service.findChild<PluginPresentation *>()->image_theme();
    const auto new_branding = theme.value("branding").toObject();
    const bool icons_changed = appearance::set_icon_theme(theme.value("icons").toObject());
    if (!icons_changed && branding == new_branding)
        return;
    if (icons_changed) {
        refresh_icons();
        service.model.refresh_fallback_icons();
    }
    if (branding != new_branding) {
        const bool mark_changed = branding.value("mark") != new_branding.value("mark") ||
                                  branding.value("color") != new_branding.value("color");
        branding = new_branding;
        if (mark_changed) {
            const auto icon = appearance::themed_logo(branding);
            qApp->setWindowIcon(icon);
            setWindowIcon(icon);
            tray.setIcon(icon);
#ifdef Q_OS_WIN
            if (!application_paths::startup_check()) {
                const bool custom_mark = branding.contains("mark") || branding.contains("color");
                desktop_platform::update_shortcut_icon(custom_mark ? icon : QIcon{});
            }
#endif
        }
    }
    emit service.theme_images_changed();
}

void MainWindow::apply_settings() {
    refresh_icons();
    for (auto *control : findChildren<QAbstractButton *>()) {
        control->setIconSize(QSize(appearance::scaled(service.settings, 20), appearance::scaled(service.settings, 20)));
        if (control->property("icon_only").toBool())
            control->setFixedWidth(appearance::scaled(service.settings, 44));
    }
    QString error;
    if (!hotkey.refresh_sequence(
            QKeySequence::fromString(
                service.settings.value("shortcuts/global", desktop_platform::default_global_shortcut()).toString(),
                QKeySequence::PortableText),
            error))
        service.notify(error);
    if (!overlay_hotkey.refresh_sequence(
            QKeySequence::fromString(
                service.settings.value("shortcuts/overlay", desktop_platform::default_overlay_shortcut()).toString(),
                QKeySequence::PortableText),
            error))
        service.notify(error);
    const QList<QStringList> shortcuts{{"focus_search", "shortcuts/search", "Ctrl+K"},
                                       {"add_items", "shortcuts/add", "Ctrl+N"},
                                       {"settings", "shortcuts/settings", "Ctrl+,"},
                                       {"launch", "shortcuts/launch", "Return"},
                                       {"new_instance", "shortcuts/new_instance", "Ctrl+Return"},
                                       {"open_folder", "shortcuts/open_folder", "Alt+Return"},
                                       {"copy_path", "shortcuts/copy_path", "Ctrl+Shift+C"},
                                       {"remove_application", "shortcuts/remove", "Delete"}};
    for (const auto &value : shortcuts)
        context.actions.value(value[0])->setShortcuts(shortcut_sequences(QKeySequence::fromString(
            service.settings.value(value[1], value[2]).toString(), QKeySequence::PortableText)));
    desktop_platform::apply_backdrop(this, appearance::is_dark(service.settings),
                                     service.settings.value("appearance/glass", false).toBool());
    refresh_actions();
    update_layout();
}

void MainWindow::update_layout() {
    if (centralWidget())
        for (auto *splitter : centralWidget()->findChildren<QSplitter *>("library_splitter"))
            if (auto *library = dynamic_cast<LibrarySplitter *>(splitter))
                library->update_layout(service.file_search_active() || service.section() == "files"
                                           ? !service.selected_file().isEmpty()
                                           : shows_applications(service) && service.selected());
}

void MainWindow::show_library() {
    if (startup_theme_pending) {
        show_requested(false, qgetenv("XDG_ACTIVATION_TOKEN"));
        return;
    }
    overlay->hide();
    if (isMinimized())
        showNormal();
    else
        show();
    raise();
    activateWindow();
    context.actions.value("focus_search")->trigger();
    if (!application_paths::startup_check()) {
        tutorial_pending = true;
        QTimer::singleShot(0, this, &MainWindow::offer_tutorial);
        QTimer::singleShot(0, this, &MainWindow::offer_catalog_review);
    }
}

void MainWindow::offer_catalog_review() {
    if (!catalog_review_pending)
        return;
    if (service.is_startup_scan()) {
        if (!isVisible() || isMinimized() || overlay->isVisible() || !shows_applications(service))
            return;
        // A background scan can finish during folder consent. Let the dialog finish navigating first.
        if (auto *modal = qobject_cast<QDialog *>(QApplication::activeModalWidget())) {
            connect(modal, &QDialog::finished, this, &MainWindow::offer_catalog_review,
                    static_cast<Qt::ConnectionType>(Qt::QueuedConnection | Qt::UniqueConnection));
            return;
        }
    }
    if (auto *tour = findChild<QDialog *>("tutorial"); tour && tour->isVisible())
        return;
    catalog_review_pending = false;
    show_catalog_review(context);
}

void MainWindow::offer_tutorial() {
    if (!service.is_ready() || service.profile_busy() || service.restart_required())
        return;
    if (tutorial_dismissed) {
        tutorial_dismissed = false;
        service.complete_first_run();
        service.complete_onboarding();
    }
    if (!tutorial_pending || !isVisible())
        return;
    tutorial_pending = false;
    if (service.is_first_run())
        show_tutorial();
}

void MainWindow::show_overlay() {
    overlay->show_search();
}

void MainWindow::show_requested(const bool quick_search, const QByteArray &activation_token) {
    if (startup_theme_pending) {
        startup_view = StartupView{quick_search, activation_token};
        check_startup_theme();
        return;
    }
#ifdef Q_OS_LINUX
    if (QGuiApplication::platformName().startsWith("wayland") && !activation_token.isEmpty() &&
        activation_token.size() <= 4096 && !activation_token.contains('\0'))
        qputenv("XDG_ACTIVATION_TOKEN", activation_token);
#endif
    if (quick_search)
        show_overlay();
    else
        show_library();
#ifdef Q_OS_LINUX
    // An activation token belongs to this show request, not the next process or request.
    qunsetenv("XDG_ACTIVATION_TOKEN");
#endif
}

void MainWindow::check_startup_theme() {
    if (!startup_theme_pending)
        return;
    const bool expired = startup_deadline.hasExpired();
    const bool ready = plugin_manager->startup_theme_ready();
    if (!expired && !ready && plugin_manager->waiting_for_startup_theme())
        return;
    startup_theme_pending = false;
    plugin_manager->finish_startup_theme();
    if (startup_view) {
        const auto view = std::exchange(startup_view, std::nullopt);
        show_requested(view->quick_search, view->activation_token);
    }
}

void MainWindow::start(const QByteArray &activation_token, const QDeadlineTimer deadline) {
    const bool startup_check = application_paths::startup_check();
#ifdef Q_OS_WIN
    if (!startup_check && !plugin_manager->has_selected_theme())
        desktop_platform::update_shortcut_icon({});
#endif
    if (service.safe_mode() && !startup_check)
        QTimer::singleShot(0, this, [this] {
            service.notify(
                QCoreApplication::translate("Fora.Deck", "Safe mode: user plugins are disabled for this session."));
        });
    const bool background = QCoreApplication::arguments().contains("--background") ||
                            service.settings.value("behavior/startup", "show").toString() == "tray";
    startup_deadline = deadline;
    startup_theme_pending = !startup_check && plugin_manager->waiting_for_startup_theme();
    if (startup_theme_pending) {
        connect(plugin_manager.get(), &PluginManager::status_changed, this, &MainWindow::check_startup_theme,
                Qt::QueuedConnection);
        const auto remaining_ns = startup_deadline.remainingTimeNSecs();
        const auto delay_ms = static_cast<int>((remaining_ns + 999'999) / 1'000'000);
        QTimer::singleShot(delay_ms, Qt::PreciseTimer, this, &MainWindow::check_startup_theme);
    } else {
        plugin_manager->finish_startup_theme();
    }
    if (!startup_check && QCoreApplication::arguments().contains("--overlay"))
        show_requested(true, activation_token);
    else if (startup_check || service.safe_mode() || !background || !tray.isVisible())
        show_requested(false, activation_token);
    else
        check_startup_theme();
    if (!startup_check) {
        QTimer::singleShot(0, this, [this] {
            if (service.updates.is_busy() || GithubTokenStore::for_profile(service.settings, service)->is_busy())
                return;
            auto *tokens = new GithubTokenStore(service.settings, &service);
            connect(tokens, &GithubTokenStore::read_finished, &service.updates, &UpdateChecker::check);
            connect(tokens, &GithubTokenStore::failed, &service, &DesktopService::notify);
            connect(tokens, &GithubTokenStore::read_finished, tokens, &QObject::deleteLater);
            connect(tokens, &GithubTokenStore::failed, tokens, &QObject::deleteLater);
            tokens->read();
        });
    }
}

void MainWindow::show_welcome() {
    if (!service.is_ready() || service.profile_busy() || service.restart_required())
        return;
    if (auto *existing = findChild<QDialog *>("welcome", Qt::FindDirectChildrenOnly)) {
        existing->raise();
        existing->activateWindow();
        return;
    }
    show_library();
    auto *dialog = new QDialog(this);
    dialog->setObjectName("welcome");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(QCoreApplication::translate("Fora.Deck", "Welcome to Fora.Deck"));
    prepare_dialog(dialog, context, {700, 640}, {480, 400});
    auto *root = new QVBoxLayout(dialog);
    root->setContentsMargins(28, 28, 28, 28);
    root->setSpacing(16);
    auto *logo = new QLabel;
    const auto logo_size = appearance::scaled(service.settings, 64);
    const auto update_logo = [logo, logo_size] { logo->setPixmap(qApp->windowIcon().pixmap(logo_size, logo_size)); };
    connect(&service, &DesktopService::theme_images_changed, logo, update_logo);
    update_logo();
    root->addWidget(logo, 0, Qt::AlignHCenter);
    root->addWidget(label(QGuiApplication::applicationDisplayName(), "heading"), 0, Qt::AlignHCenter);
    root->addWidget(label(QCoreApplication::translate("Fora.Deck", "Your applications. One home."), "heading"));
    root->addWidget(label(
        QCoreApplication::translate("Fora.Deck", "Choose how to start. You can return to this screen in Settings."),
        "muted"));
    auto *contents = new QWidget;
    auto *cards = new QVBoxLayout(contents);
    cards->setContentsMargins(0, 0, 0, 0);
    const auto choice = [=, this](const QString &title, const QString &description, const QString &icon,
                                  const std::function<void()> &callback) {
        auto *card = new QFrame;
        card->setProperty("card", true);
        auto *layout = new QVBoxLayout(card);
        layout->setContentsMargins(16, 12, 16, 12);
        auto *control = button(title, nullptr, icon);
        layout->addWidget(control);
        layout->addWidget(label(description, "muted"));
        cards->addWidget(card);
        connect(control, &QPushButton::clicked, dialog, [=, this] {
            dialog->accept();
            QTimer::singleShot(0, this, callback);
        });
    };
    choice(
        QCoreApplication::translate("Fora.Deck", "Find a file"),
        QCoreApplication::translate("Fora.Deck", "Connect one folder and optionally search for text in screenshots."),
        "search", [this] { service.setup_file_search(this); });
    choice(QCoreApplication::translate("Fora.Deck", "Find my applications"),
           QCoreApplication::translate("Fora.Deck", "Review installed applications and choose what to keep."), "scan",
           [this] { service.discover(); });
    choice(QCoreApplication::translate("Fora.Deck", "Add an application manually"),
           QCoreApplication::translate("Fora.Deck", "Choose a file or shortcut to add it to your library."), "add",
           [this] { context.actions.value("add_application")->trigger(); });
    choice(QCoreApplication::translate("Fora.Deck", "Restore my library"),
           QCoreApplication::translate("Fora.Deck", "Preview and restore a complete .foradeckprofile backup."),
           "folder", [this] { select_profile_restore(context, this); });
    root->addWidget(ui_helpers::scroll(contents), 1);
    auto *later = button(QCoreApplication::translate("Fora.Deck", "Start with an empty library"), "quiet");
    auto *tour = button(QCoreApplication::translate("Fora.Deck", "Take a quick tour"));
    tour->setIcon(appearance::icon("help"));
    tour->setProperty("appearance_icon", "help");
    root->addWidget(tour);
    connect(tour, &QPushButton::clicked, dialog, [this, dialog] {
        dialog->accept();
        QTimer::singleShot(0, this, &MainWindow::show_tutorial);
    });
    root->addWidget(later);
    connect(later, &QPushButton::clicked, dialog, &QDialog::reject);
    connect(dialog, &QDialog::finished, &service, &DesktopService::complete_onboarding);
    dialog->setWindowModality(Qt::WindowModal);
    dialog->open();
}

void MainWindow::show_tutorial() {
    if (auto *existing = findChild<QDialog *>("tutorial")) {
        existing->raise();
        existing->activateWindow();
        return;
    }
    auto *parent = QApplication::activeModalWidget();
    auto *dialog = new QDialog(parent ? parent : this);
    dialog->setObjectName("tutorial");
    connect(dialog, &QDialog::finished, this, &MainWindow::offer_catalog_review, Qt::QueuedConnection);
    connect(dialog, &QDialog::finished, this, [this] {
        tutorial_pending = false;
        tutorial_dismissed = true;
        offer_tutorial();
    });
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(QCoreApplication::translate("Fora.Deck", "A quick tour of Fora.Deck"));
    prepare_dialog(dialog, context, {640, 448}, {420, 320});
    auto *root = new QVBoxLayout(dialog);
    root->setContentsMargins(24, 20, 24, 20);
    root->setSpacing(16);
    auto *header = new QHBoxLayout;
    header->setSpacing(16);
    auto *progress = label("", "muted");
    progress->setWordWrap(false);
    header->addWidget(progress);
    auto *bar = new QProgressBar;
    bar->setObjectName("tutorial_progress");
    bar->setTextVisible(false);
    bar->setFixedHeight(8);
    header->addWidget(bar, 1);
    auto *skip = button(QCoreApplication::translate("Fora.Deck", "Skip tour"), "quiet");
    skip->setObjectName("tutorial_skip");
    skip->setAutoDefault(false);
    header->addWidget(skip);
    connect(skip, &QPushButton::clicked, dialog, &QDialog::reject);
    root->addLayout(header);
    auto *pages = new QStackedWidget;
    const QList<QStringList> topics{
        {"library", QCoreApplication::translate("Fora.Deck", "Build your library"),
         QCoreApplication::translate(
             "Fora.Deck", "Drag an app or shortcut into the window. To add several apps at once, scan your "
                          "computer and choose which ones to keep. Removing a library entry leaves its files on "
                          "disk."),
         QCoreApplication::translate("Fora.Deck", "Library actions (…) → Find installed applications")},
        {"search", QCoreApplication::translate("Fora.Deck", "Find apps by name or tag"),
         QCoreApplication::translate(
             "Fora.Deck", "Search by name, alias or filename. Add #work to show only apps with that tag, or "
                          "-#games to exclude games. Quick search also opens paths and calculates expressions."),
         QCoreApplication::translate("Fora.Deck", "#work browser     ·     (2 + 3) * 4")},
        {"saved_file", QCoreApplication::translate("Fora.Deck", "Keep documents handy"),
         QCoreApplication::translate(
             "Fora.Deck", "Drop a document into My files or connect a folder. To find a screenshot by its words, "
                          "enable text recognition and type the error code. You can copy or drag the result."),
         QCoreApplication::translate("Fora.Deck", "Example search → LNK2019")},
        {"workspaces", QCoreApplication::translate("Fora.Deck", "Reopen a project"),
         QCoreApplication::translate(
             "Fora.Deck", "Save apps, folders, documents and links together in a workspace. Type @ followed by "
                          "its name in quick search to find it again."),
         QCoreApplication::translate("Fora.Deck", "@Design     ·     @Study")},
        {"plugin", QCoreApplication::translate("Fora.Deck", "Add plugins and themes"),
         QCoreApplication::translate(
             "Fora.Deck", "Check the author and permissions in the plugin market. After installation, enable the "
                          "plugin in My plugins. For a theme, also select it in Settings → Appearance."),
         QCoreApplication::translate("Fora.Deck", "Plugins → Plugin market → Install")},
        {"keyboard", QCoreApplication::translate("Fora.Deck", "Set up keyboard shortcuts"),
         QCoreApplication::translate("Fora.Deck",
                                     "Choose shortcuts for the library and quick search. To launch a favorite app "
                                     "directly, assign a shortcut in its editor."),
         QCoreApplication::translate("Fora.Deck", "Settings → Keyboard shortcuts")},
        {"profile", QCoreApplication::translate("Fora.Deck", "Back up your library"),
         QCoreApplication::translate(
             "Fora.Deck", "A profile backup keeps your library, workspaces and settings together. "
                          "Copy your documents separately. You can reopen this tour in Settings → Quick help."),
         QCoreApplication::translate("Fora.Deck", "Settings → Profile → Back up profile…")}};
    for (const auto &topic : topics) {
        auto *contents = new QWidget;
        auto *layout = new QVBoxLayout(contents);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(16);
        auto *title = new QHBoxLayout;
        title->setSpacing(14);
        auto *icon = new QLabel;
        const auto refresh_icon = [this, icon, icon_name = topic[0]] {
            const auto size = appearance::scaled(service.settings, 36);
            icon->setPixmap(appearance::icon(icon_name, palette().color(QPalette::WindowText)).pixmap(size, size));
        };
        connect(&service, &DesktopService::appearance_changed, icon, refresh_icon);
        connect(&service, &DesktopService::theme_images_changed, icon, refresh_icon);
        refresh_icon();
        title->addWidget(icon, 0, Qt::AlignVCenter);
        title->addWidget(label(topic[1], "heading"), 1);
        layout->addLayout(title);
        layout->addWidget(label(topic[2]));
        if (topic[0] == "library" || topic[0] == "saved_file") {
            auto *folder = button(QCoreApplication::translate("Fora.Deck", "Find a file"), nullptr, "search");
            folder->setObjectName("tutorial_find_file");
            folder->setAutoDefault(false);
            layout->addWidget(folder, 0, Qt::AlignLeft);
            connect(folder, &QPushButton::clicked, dialog, [this, dialog] {
                dialog->accept();
                QTimer::singleShot(0, this, [this] { service.setup_file_search(this); });
            });
        }
        layout->addStretch();
        auto *divider = new QFrame;
        divider->setObjectName("settings_divider");
        divider->setFixedHeight(1);
        layout->addWidget(divider);
        layout->addWidget(label(topic[3], "subheading"));
        auto *page = ui_helpers::scroll(contents);
        pages->addWidget(page);
    }
    bar->setRange(0, pages->count());
    auto *surface = new QFrame;
    surface->setObjectName("tutorial_surface");
    surface->setProperty("card", true);
    auto *body = new QVBoxLayout(surface);
    body->setContentsMargins(22, 20, 22, 20);
    auto *transition = new PageTransition(pages);
    transition->setAutoFillBackground(false);
    body->addWidget(transition);
    root->addWidget(surface, 1);
    auto *controls = new QHBoxLayout;
    auto *back = button(QCoreApplication::translate("Fora.Deck", "Back"));
    auto *next = button("", "primary");
    back->setObjectName("tutorial_back");
    next->setObjectName("tutorial_next");
    next->setDefault(true);
    controls->addWidget(back);
    controls->addStretch();
    controls->addWidget(next);
    root->addLayout(controls);
    const auto update = [=] {
        bar->setValue(pages->currentIndex() + 1);
        progress->setText(QCoreApplication::translate("Fora.Deck", "Step %1 of %2")
                              .arg(pages->currentIndex() + 1)
                              .arg(pages->count()));
        back->setEnabled(pages->currentIndex() > 0);
        next->setText(pages->currentIndex() + 1 == pages->count() ? QCoreApplication::translate("Fora.Deck", "Finish")
                                                                  : QCoreApplication::translate("Fora.Deck", "Next"));
    };
    connect(back, &QPushButton::clicked, dialog, [=] { pages->setCurrentIndex(pages->currentIndex() - 1); });
    connect(next, &QPushButton::clicked, dialog, [=] {
        if (pages->currentIndex() + 1 == pages->count())
            dialog->accept();
        else
            pages->setCurrentIndex(pages->currentIndex() + 1);
    });
    connect(pages, &QStackedWidget::currentChanged, dialog, [=] {
        update();
        transition->start();
    });
    update();
    dialog->setWindowModality(Qt::WindowModal);
    dialog->open();
}

void MainWindow::changeEvent(QEvent *const event) {
    QMainWindow::changeEvent(event);
    if (event->type() == QEvent::ActivationChange && isActiveWindow() && catalog_review_pending)
        QTimer::singleShot(0, this, &MainWindow::offer_catalog_review);
}

void MainWindow::closeEvent(QCloseEvent *const event) {
    if (!service.profile_busy() && !service.restart_required()) {
        service.settings.setValue("window/geometry", saveGeometry());
        service.settings.sync();
    }
    if (!quitting && service.settings.value("behavior/close_to_tray", true).toBool() && tray.isVisible()) {
        hide();
        event->ignore();
        return;
    }
    quitting = true;
    if (service.saving_catalog()) {
        // Keep processing results so a failed save can leave the window open and show its error.
        event->ignore();
        return;
    }
    event->accept();
    qApp->quit();
}

void MainWindow::resizeEvent(QResizeEvent *const event) {
    QMainWindow::resizeEvent(event);
    update_layout();
}

bool MainWindow::can_add_items() const {
    return service.is_ready() && !service.profile_busy() && !service.restart_required();
}

void MainWindow::open_add_items() {
    static const QString id = "add_items_dialog";
    const bool already_open = findChild<QDialog *>(id, Qt::FindDirectChildrenOnly);
    open_dialog(id, context);
    if (already_open)
        return;
    if (auto *dialog = findChild<QDialog *>(id, Qt::FindDirectChildrenOnly)) {
        connect(dialog, &QDialog::accepted, this, [this, dialog] {
            if (!can_add_items())
                return;
            if (dialog->property("prepare_attachments").toBool())
                service.attachments->show(this);
            else if (dialog->property("manual_application").toBool())
                context.actions.value("add_application")->trigger();
            else
                review_add_items(dialog->property("selected_paths").toStringList());
        });
    }
}

void MainWindow::review_add_applications(const QStringList &paths) {
    if (!can_add_items() || paths.isEmpty())
        return;
    if (paths.size() > 1) {
        if (service.is_discovering())
            service.notify(QCoreApplication::translate(
                "Fora.Deck", "Wait for the current scan or import to finish, then try again."));
        else
            service.preview_files(paths);
        return;
    }
    auto editor_context = context;
    editor_context.parameters.insert("initial_application_path", paths.first());
    open_dialog("application_editor", editor_context);
}

void MainWindow::review_add_items(const QStringList &paths) {
    QStringList applications;
    QStringList documents;
    for (const auto &path : paths) {
        const QFileInfo info(path);
        if (!FileManager::supports_file_extension(info.suffix()) && Application::is_application_file_candidate(info))
            applications.append(path);
        else
            documents.append(path);
    }
    applications.removeDuplicates();
    if (documents.isEmpty()) {
        review_add_applications(applications);
        return;
    }
    auto files_context = context;
    files_context.parameters.insert("initial_file_paths", documents);
    files_context.parameters.insert("pending_applications", !applications.isEmpty());
    open_dialog("add_files_dialog", files_context);
    if (!applications.isEmpty())
        if (auto *dialog = findChild<QDialog *>("add_files_dialog", Qt::FindDirectChildrenOnly))
            connect(
                dialog, &QDialog::accepted, this, [this, applications] { review_add_applications(applications); },
                Qt::SingleShotConnection);
}

void MainWindow::dragEnterEvent(QDragEnterEvent *const event) {
    if (!can_add_items() || service.is_discovering() || local_drop_paths(*event).isEmpty()) {
        event->ignore();
        return;
    }
    event->setDropAction(Qt::CopyAction);
    event->accept();
}

void MainWindow::dropEvent(QDropEvent *const event) {
    const auto paths = local_drop_paths(*event);
    if (!can_add_items() || service.is_discovering() || paths.isEmpty()) {
        event->ignore();
        return;
    }
    review_add_items(paths);
    event->setDropAction(Qt::CopyAction);
    event->accept();
}
