#ifndef FORADECK_MAIN_WINDOW_H
#define FORADECK_MAIN_WINDOW_H

#include <memory>
#include <optional>
#include <QDeadlineTimer>
#include <QJsonObject>
#include <QMainWindow>
#include <QSystemTrayIcon>

#include "DesktopService.h"
#include "PlatformIntegration.h"
#include "SearchOverlay.h"
#include "UiRegistry.h"

class MainWindow : public QMainWindow {
    Q_OBJECT
private:
    DesktopService &service;
    UiRegistry registry;
    ui_context context;
    GlobalHotkey hotkey;
    GlobalHotkey overlay_hotkey;
    std::unique_ptr<SearchOverlay> overlay;
    QSystemTrayIcon tray;
    std::unique_ptr<class PluginManager> plugin_manager;
    QJsonObject branding;
    struct StartupView {
        bool quick_search;
        QByteArray activation_token;
    };
    std::optional<StartupView> startup_view;
    QDeadlineTimer startup_deadline;
    bool startup_theme_pending = false;
    void check_startup_theme();

    bool quitting = false;
    bool tutorial_pending = false;
    bool tutorial_dismissed = false;
    bool catalog_review_pending = false;
    void offer_catalog_review();
    void offer_tutorial();
    void show_welcome();
    void show_tutorial();
    void create_actions();
    void refresh_actions();
    void refresh_icons();
    void apply_theme_images();
    void apply_settings();
    void update_layout();
    bool can_add_items() const;
    void open_add_items();
    void review_add_items(const QStringList &paths);
    void review_add_applications(const QStringList &paths);

protected:
    void changeEvent(QEvent *event) override;
    void closeEvent(QCloseEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;

public:
    explicit MainWindow(DesktopService &service);
    ~MainWindow() override;
    void show_library();
    void show_overlay();
    void show_requested(bool quick_search, const QByteArray &activation_token = {});
    void start(const QByteArray &activation_token = {},
               QDeadlineTimer deadline = QDeadlineTimer(2000, Qt::PreciseTimer));
};

#endif
