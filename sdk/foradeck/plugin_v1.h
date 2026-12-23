#ifndef FORADECK_PLUGIN_V1_H
#define FORADECK_PLUGIN_V1_H

#include <functional>
#include <QFuture>
#include <QJsonObject>
#include <QObject>
#include <utility>

#define FORADECK_PLUGIN_V1_IID "io.github.ForaSource.ForaDeck.Plugin/1.0"

namespace foradeck::plugin {
// Results are JSON objects containing either "result" or "error" (with a stable "code").
// Use the host and its views on the GUI thread between start() and stop().
class PluginHost {
public:
    using Reply = QFuture<QJsonObject>;
    using Handler = std::function<void(const QJsonObject &)>;
    using Unsubscribe = std::function<void()>;

    class Collection {
    public:
        Reply list(const QJsonObject &options = {}) const { return call(".list", {{"options", options}}); }
        Reply count(const QJsonObject &options = {}) const { return call(".count", {{"options", options}}); }
        Reply get(const QString &id) const { return call(".get", {{"id", id}}); }
        Reply propose_create(const QJsonObject &draft) const { return call(".proposeCreate", {{"draft", draft}}); }
        Reply propose_update(const QJsonValue &target, const QJsonObject &patch) const {
            return call(".proposeUpdate", {{"target", target}, {"patch", patch}});
        }
        Reply propose_remove(const QJsonValue &target) const { return call(".proposeRemove", {{"target", target}}); }
        Unsubscribe on_changed(Handler handler) const {
            return host.subscribe(prefix + ".changed", std::move(handler));
        }

    private:
        friend class PluginHost;
        Collection(PluginHost &host, QString prefix) : host(host), prefix(std::move(prefix)) {}
        Reply call(const char *suffix, const QJsonObject &parameters) const {
            return host.request(prefix + QLatin1String(suffix), parameters);
        }
        PluginHost &host;
        QString prefix;
    };

    class Catalog {
    public:
        Collection applications() const { return Collection(host, "catalog.applications"); }
        Collection tags() const { return Collection(host, "catalog.tags"); }
        Collection saved_filters() const { return Collection(host, "catalog.savedFilters"); }

    private:
        friend class PluginHost;
        explicit Catalog(PluginHost &host) : host(host) {}
        PluginHost &host;
    };

    class Themes {
    public:
        Reply publish(const QJsonObject &theme) const { return host.request("ui.themes.publish", {{"theme", theme}}); }

    private:
        friend class PluginHost;
        explicit Themes(PluginHost &host) : host(host) {}
        PluginHost &host;
    };

    class Regions {
    public:
        Reply publish_layout(const QString &region, const QJsonObject &layout) const {
            return host.request("ui.regions.publishLayout", {{"region", region}, {"layout", layout}});
        }

    private:
        friend class PluginHost;
        explicit Regions(PluginHost &host) : host(host) {}
        PluginHost &host;
    };

    class Panels {
    public:
        Reply publish(const QJsonObject &panel) const { return host.request("ui.panels.publish", {{"panel", panel}}); }
        Reply update(const QJsonObject &patch) const { return host.request("ui.panels.update", {{"patch", patch}}); }
        Unsubscribe on_interaction(Handler handler) const {
            return host.subscribe("ui.panels.interaction", std::move(handler));
        }

    private:
        friend class PluginHost;
        explicit Panels(PluginHost &host) : host(host) {}
        PluginHost &host;
    };

    class Pages {
    public:
        Reply publish(const QString &id, const QJsonObject &page) const {
            return host.request("ui.pages.publish", {{"id", id}, {"page", page}});
        }
        Reply update(const QString &id, const QJsonObject &patch) const {
            return host.request("ui.pages.update", {{"id", id}, {"patch", patch}});
        }
        Unsubscribe on_interaction(Handler handler) const {
            return host.subscribe("ui.pages.interaction", std::move(handler));
        }

    private:
        friend class PluginHost;
        explicit Pages(PluginHost &host) : host(host) {}
        PluginHost &host;
    };

    class Ui {
    public:
        Reply validate(const QJsonObject &changes) const { return host.request("ui.validate", {{"changes", changes}}); }
        Reply publish(const QJsonObject &changes) const { return host.request("ui.publish", {{"changes", changes}}); }
        Themes themes() const { return Themes(host); }
        Regions regions() const { return Regions(host); }
        Panels panels() const { return Panels(host); }
        Pages pages() const { return Pages(host); }

    private:
        friend class PluginHost;
        explicit Ui(PluginHost &host) : host(host) {}
        PluginHost &host;
    };

    virtual ~PluginHost() = default;
    Reply describe() { return request("describe", {}); }
    Catalog catalog() { return Catalog(*this); }
    Collection workspaces() { return Collection(*this, "workspaces"); }
    Collection scenarios() { return Collection(*this, "scenarios"); }
    Ui ui() { return Ui(*this); }

protected:
    virtual Reply request(const QString &method, const QJsonObject &parameters) = 0;
    virtual Unsubscribe subscribe(const QString &event, Handler handler) = 0;
};

class PluginV1 {
public:
    virtual ~PluginV1() = default;
    virtual void start(PluginHost &host) = 0;
    virtual void stop() {}
};
}

Q_DECLARE_INTERFACE(foradeck::plugin::PluginV1, FORADECK_PLUGIN_V1_IID)

#endif
