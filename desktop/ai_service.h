#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QObject>
#include <QPointer>
#include <QQueue>

#include "AssistantTools.h"
#include "PluginCatalog.h"
#include "UiRegistry.h"

class AiCloud;
class DesktopService;
class NotificationBanner;
class QDialog;
class SystemMonitor;

class AiService final : public QObject {
    Q_OBJECT

public:
    using completion = std::function<void(QJsonObject)>;
    using channel = foradeck::ai::channel;

    AiService(DesktopService &service, QWidget &window);
    ~AiService() override;
    void reload();
    AiCloud &cloud() const { return *provider; }
    QString endpoint() const { return connection_id; }
    QStringList activity() const { return entries; }
    bool paired() const { return approved; }
    void disconnect_client();
    void cancel_cloud();
    void request(channel origin, const QString &name, QJsonObject arguments, completion completed);
    void notify(const QString &message);
    static QWidget *dialog(const ui_context &context, QWidget *parent);
    static QList<QPair<QString, QString>> permission_labels();

signals:
    void changed();

private:
    friend class AiCloud;
    friend class AssistantTest;
    struct task {
        const foradeck::ai::tool *entry;
        channel origin;
        foradeck::ai::policy access;
        QString model;
        quint64 profile;
        QString id;
        QByteArray fingerprint;
        std::shared_ptr<std::atomic_bool> active = std::make_shared<std::atomic_bool>(true);
        QJsonObject outcome;
        QString interruption;
        QVector<qint64> targets;
        QPointer<QDialog> dialog;
        completion completed;
    };
    using job = std::shared_ptr<task>;

    DesktopService &service;
    QWidget &window;
    SystemMonitor &monitor;
    PluginCatalog catalog;
    AiCloud *provider = nullptr;
    QPointer<NotificationBanner> banner;
    QLocalServer server;
    QPointer<QLocalSocket> client;
    QPointer<QDialog> pairing;
    QString connection_id;
    bool approved = false;
    bool reading = false;
    QStringList entries;
    QHash<QString, job> receipts;
    // Keep deduplication and terminal status until reload, evict only bulk details in completion order.
    static constexpr qsizetype target_budget = 2 * 1024 * 1024 / sizeof(qint64);
    QQueue<job> detailed_receipts;
    qsizetype retained_targets = 0;
    QHash<quint64, job> worker_requests;
    QList<QJsonObject> reports;
    quint64 ai_run = 0;
    qint64 ai_scenario = 0;
    std::function<bool()> scenario_still_allowed;
    quint64 ai_scan = 0;
    channel scan_channel = channel::mcp;
    channel run_channel = channel::mcp;
    channel scenario_channel = channel::mcp;
    QByteArray file_salt;

    void accept_client();
    void read_message();
    void revoke(channel origin);
    void cancel(const job &work, const QString &reason);
    bool current(const job &work) const;
    void finish(const job &work, QJsonObject data);
    void retain_targets(const job &work);
    static QJsonObject receipt(const job &work);
    static QJsonObject usage_summary(const QJsonObject &snapshot);
    void confirm(const job &work, const QJsonObject &details, std::function<void()> apply);
    void dispatch(const job &work, const QJsonObject &args);
    void collection_request(const job &work, QJsonObject args);
    void file_request(const job &work, const QJsonObject &args);
    void wait_for_worker(const job &work, quint64 request);
    QString source(channel origin) const;
    void log(const job &work, const QJsonObject &result);
};
