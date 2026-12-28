#include <QJsonArray>
#include <QRegularExpression>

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

    static QString workspace_label(QString name) {
        static const QRegularExpression controls(R"([\p{Cc}\p{Cf}\p{Zl}\p{Zp}])");
        name.remove(controls);
        return name.trimmed().isEmpty() ? QStringLiteral("Workspace") : name;
    }

    PluginHost::Reply publish(QJsonArray rows) {
        rows.append(QJsonObject{{"type", "button"}, {"id", "refresh"}, {"text", "Refresh"}});
        return host->ui().panels().publish({{"title", "Workspaces"}, {"elements", rows}});
    }

    void refresh() {
        host->workspaces().list({{"limit", 20}}).then(this, [this](const QJsonObject &reply) {
            if (!host)
                return;
            QJsonArray rows;
            const auto items = reply.value("result").toObject().value("items").toArray();
            for (const auto &item : items) {
                const auto label = workspace_label(item.toObject().value("name").toString());
                rows.append(QJsonObject{{"type", "label"}, {"text", label}});
            }
            publish(rows).then(this, [this](const QJsonObject &result) {
                if (host && result.contains("error"))
                    publish({QJsonObject{{"type", "label"}, {"text", "Could not display the workspace list."}}});
            });
        });
    }
};

#include "workspace_plugin.moc"
