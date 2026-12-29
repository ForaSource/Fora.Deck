#ifndef FORADECK_PLUGIN_CATALOG_H
#define FORADECK_PLUGIN_CATALOG_H

#include <atomic>
#include <functional>
#include <memory>
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QSet>

#include "CatalogTypes.h"

class DesktopService;
class QDialog;
class QWidget;

class PluginCatalog final : public QObject {
    Q_OBJECT

public:
    using Completion = std::function<void(const QJsonObject &)>;

    PluginCatalog(DesktopService &service, QWidget *confirmation_parent, QObject *parent = nullptr);
    void call(const QString &method, const QJsonObject &params, const QSet<QString> &grants,
              const std::shared_ptr<std::atomic_bool> &active, Completion complete, const QString &source = {});
    void cancel_inactive();

signals:
    void collection_changed(const QString &collection, bool sensitive_only);

private:
    friend class AiService;
    enum class review { plugin, assistant, approved };
    void submit(const QString &method, const QJsonObject &params, const QSet<QString> &grants,
                const std::shared_ptr<std::atomic_bool> &active, Completion complete, const QString &source,
                review approval);
    DesktopService &service;
    QPointer<QWidget> confirmation_parent;
    QPointer<QDialog> confirmation;
    std::shared_ptr<std::atomic_bool> confirmation_session;
    quint64 confirmation_profile = 0;
    QByteArray revision_key;
    catalog_snapshot observed;
    QHash<quint64, Completion> queued;
    QHash<quint64, qint64> saved_ids;

    void catalog_changed();
};

#endif
