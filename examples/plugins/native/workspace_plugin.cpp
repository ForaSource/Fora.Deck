#include <QJsonArray>

#include "foradeck/plugin_v1.h"

using foradeck::plugin::PluginHost;
using foradeck::plugin::PluginV1;

class WorkspacePlugin final : public QObject, public PluginV1 {
    Q_OBJECT
    Q_PLUGIN_METADATA(IID FORADECK_PLUGIN_V1_IID)
    Q_INTERFACES(foradeck::plugin::PluginV1)

public:
    void start(PluginHost &host) override {
        this->host = &host;
        workspace_subscription = host.workspaces().on_changed([this](const QJsonObject &) { refresh(); });
        panel_subscription = host.ui().panels().on_interaction([this](const QJsonObject &event) {
            if (event.value("id").toString() == "refresh")
                refresh();
        });
        refresh();
    }

    void stop() override {
        workspace_subscription();
        panel_subscription();
        host = nullptr;
    }

private:
    PluginHost *host = nullptr;
    PluginHost::Unsubscribe workspace_subscription;
    PluginHost::Unsubscribe panel_subscription;

    void refresh() {
        host->workspaces().list({{"limit", 20}}).then(this, [this](const QJsonObject &reply) {
            if (!host)
                return;
            QJsonArray rows;
            const auto items = reply.value("result").toObject().value("items").toArray();
            for (const auto &item : items)
                rows.append(QJsonObject{{"type", "label"}, {"text", item.toObject().value("name")}});
            rows.append(QJsonObject{{"type", "button"}, {"id", "refresh"}, {"text", "Refresh"}});
            host->ui().panels().publish({{"title", "Workspaces"}, {"elements", rows}});
        });
    }
};

#include "workspace_plugin.moc"
