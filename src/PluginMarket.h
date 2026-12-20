#ifndef FORADECK_PLUGIN_MARKET_H
#define FORADECK_PLUGIN_MARKET_H

#include <functional>
#include <QMap>
#include <QObject>
#include <QUrl>

#include "PluginPackage.h"

class QNetworkAccessManager;
class QTimer;

namespace foradeck {
struct market_plugin {
    plugin_package package;
    QString author;
    QString description;
    QString description_ru;
    QMap<QString, QByteArray> hashes;
    QByteArray manifest;
    QByteArray readme;
    QString revision = QStringLiteral("main");
    bool read_only = false;

    bool source_only() const { return hashes.contains("manifest.json.in"); }
    bool read_metadata(const QByteArray &json, const QByteArray &documentation);
    QUrl github_url() const;
    QUrl raw_url(const QString &file) const;
};

QVector<market_plugin> market_index(const QByteArray &data, QString &error);
plugin_package install_market_plugin(const market_plugin &plugin, const QByteArray &entry, const QByteArray &license,
                                     const QString &profile_directory, const QStringList &external_manifests);
bool remove_market_plugin(const plugin_package &package, const QString &profile_directory);

class PluginMarket final : public QObject {
    Q_OBJECT
public:
    explicit PluginMarket(QObject *parent, QNetworkAccessManager *manager = nullptr);
    void refresh();
    void download(const QString &id);
    const QVector<market_plugin> &plugins() const { return available; }
    bool busy() const { return loading || !downloading.isEmpty(); }
    const QString &active_id() const { return downloading; }
    const QString &error() const { return load_error; }

signals:
    void changed();
    void downloaded(const market_plugin &plugin, const QByteArray &entry, const QByteArray &license);

private:
    void get(const QUrl &url, qint64 limit, std::function<void(QByteArray)> complete);
    void load_next();
    void load_fallback(bool api_unavailable);
    void finish_refresh();
    void download_files(const market_plugin &plugin);
    QNetworkAccessManager *network;
    QTimer *refresh_timeout;
    QVector<market_plugin> available;
    QVector<market_plugin> incoming;
    QVector<market_plugin> pending;
    bool has_index = false;
    int in_flight = 0;
    bool loading = false;
    QString downloading;
    QString load_error;
};
}
#endif
