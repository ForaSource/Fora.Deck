#ifndef FORADECK_PLUGIN_MANAGER_H
#define FORADECK_PLUGIN_MANAGER_H

#include <map>
#include <memory>
#include <QSettings>

#include "PluginCatalog.h"
#include "PluginMarket.h"
#include "PluginPackage.h"
#include "PluginPresentation.h"

class DesktopService;
class PluginRunner;
class QWidget;

class PluginManager final : public QObject {
    Q_OBJECT
public:
    PluginManager(DesktopService &service, QWidget &window, bool startup_theme = false);
    ~PluginManager() override;
    bool has_selected_theme() const;
    bool waiting_for_startup_theme() const;
    bool startup_theme_ready() const;
    void finish_startup_theme();
    QString selected_theme() const;
    QList<QPair<QString, QString>> available_themes() const;
    QWidget *create_page(QWidget *parent);
    static QString mcp_configuration(const QString &connection = {});

private:
    friend class AiService;
    friend class AssistantTest;
    friend class PluginJavaScriptTest;
    friend class PluginNativeTest;
    struct change_result {
        bool saved = false;
        bool running = false;
        bool removed = false;
        bool failed = false;
    };
    struct Session;
    using Completion = std::function<void(const QJsonObject &)>;
    void clear_profile_approvals();
    void refresh();
    bool can_install() const;
    void install(const foradeck::market_plugin &plugin, const QByteArray &entry, const QByteArray &license);
    bool can_restore(const foradeck::plugin_package &package) const;
    bool restore_entry(const foradeck::plugin_package &package, const foradeck::market_plugin &plugin,
                       const QByteArray &entry, const QByteArray &license);
    change_result uninstall(const foradeck::plugin_package &package, const std::function<bool()> &current = {});
    void add_external_manifest(const QString &path);
    bool save_external_manifests(const QStringList &paths);
    void synchronize();
    void start(const foradeck::plugin_package &package);
    void stop(const QString &id);
    void request(const QString &id, const QString &method, const QJsonObject &params, Completion complete);
    void send_event(std::shared_ptr<Session> session, const QString &event, const QJsonObject &data);
    void stop_native(Session &session);
    void update_presentation();
    void choose_background(const foradeck::plugin_package &package);
    void clear_background(const foradeck::plugin_package &package);
    QByteArray loaded_background;
    bool approved(const foradeck::plugin_package &package) const;
    QString setting_key(const foradeck::plugin_package &package, const QString &key) const;
    QSet<QString> grants(const foradeck::plugin_package &package) const;
    bool save_approvals(const QVariantMap &changes);
    QVariantMap revoked_approvals(const foradeck::plugin_package &package) const;
    change_result set_enabled(const QString &id, bool enabled, const std::function<bool()> &current = {});
    void edit_permissions(const foradeck::plugin_package &package, QWidget *parent);
    QString set_grants(const foradeck::plugin_package &package, const QSet<QString> &values);

    DesktopService &service;
    QWidget &window;
    QSettings approvals;
    std::function<bool()> allow_approval_write;
    std::function<bool(PluginRunner &, const QByteArray &)> start_script;
    QString profile_directory;
    const QString interface_language;
    QVector<foradeck::plugin_package> packages;
    PluginPresentation presentation;
    PluginCatalog catalog;
    foradeck::PluginMarket market{this};
    std::function<bool()> market_approval;
    QHash<QString, QString> errors;
    QSet<QString> attempted_native;
    std::map<QString, std::shared_ptr<Session>> sessions;
    bool prioritize_startup_theme = false;
    bool profile_invalidated = false;
    bool profile_suspended = false;

signals:
    void status_changed();
    void installed(const QString &path);
};

#endif
