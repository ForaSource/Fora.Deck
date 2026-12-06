#ifndef FORADECK_MAIN_WINDOW_H
#define FORADECK_MAIN_WINDOW_H

#include <memory>
#include <QJsonObject>
#include <QMainWindow>
#include <QPluginLoader>
#include <QSystemTrayIcon>
#include <vector>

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
    std::vector<std::unique_ptr<QPluginLoader>> plugins;
    std::unique_ptr<class PluginManager> plugin_manager;
    QJsonObject branding;
    bool quitting = false;
    bool welcome_offered = false;
    void show_welcome();
    void show_tutorial();
    void create_actions();
    void refresh_actions();
    void refresh_icons();
    void apply_theme_images();
    void apply_settings();
    void load_plugins();
    void update_layout();
    bool can_add_items() const;
    void open_add_items();
    void review_add_items(const QStringList &paths);
    void review_add_applications(const QStringList &paths);

protected:
    void closeEvent(QCloseEvent *event) override;
    void resizeEvent(QResizeEvent *event) override;
    void dragEnterEvent(QDragEnterEvent *event) override;
    void dropEvent(QDropEvent *event) override;

public:
    explicit MainWindow(DesktopService &service);
    ~MainWindow() override;
    void show_library();
    void show_overlay();
    void start();
};

#endif
