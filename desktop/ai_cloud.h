#pragma once

#include <QElapsedTimer>
#include <QHash>
#include <QNetworkAccessManager>
#include <QPointer>
#include <QQueue>

#include "AssistantTools.h"
#include "CatalogTypes.h"
#include "GithubTokenStore.h"

class AiService;
class DesktopService;
class SystemMonitor;

class AiCloud final : public QObject {
    Q_OBJECT

public:
    AiCloud(AiService &actions, DesktopService &service, SystemMonitor &monitor);
    bool busy() const;
    bool store_busy() const;
    void configure();
    void save_key(const QString &provider, const QString &value);
    void delete_key(const QString &provider);
    QVector<qint64> selected_ids() const;
    void ask(const QString &mode, const QString &task = {});
    void cancel();
    QString summary() const { return headline; }
    QString answer() const { return feedback; }
    QString answer_markdown() const { return markdown; }
    QString provider_status() const { return provider_feedback; }
    QString status() const { return provider_operation ? provider_feedback : feedback; }
    bool has_payload() const { return !sent.isEmpty(); }
    quint64 payload_revision() const { return sent_revision; }
    QString last_payload() const { return QString::fromUtf8(sent); }

signals:
    void changed();
    void finished(const QString &message);

private:
    friend class AssistantTest;
    struct pending_request {
        QString provider;
        QString model;
        QString mode;
        QStringList actions;
        foradeck::ai::policy access;
        QJsonObject context;
        QByteArray payload;
        quint64 generation = 0;
        QHash<QString, app_record> selected;
        quint64 run = 0;
        bool submitted = false;
        QString outcome;
    };
    AiService &actions;
    DesktopService &service;
    SystemMonitor &monitor;
    ProfileSecretStore openai;
    ProfileSecretStore anthropic;
    QNetworkAccessManager network;
    QPointer<QNetworkReply> reply;
    std::optional<pending_request> pending;
    QQueue<foradeck::ai::proposal> suggestions;
    QString headline;
    QString feedback;
    QString markdown;
    QString provider_feedback;
    bool provider_operation = false;
    QByteArray sent;
    quint64 sent_revision = 0;
    quint64 generation = 0;
    quint64 last_run = 0;
    qint64 high_since = 0;
    qint64 last_sample = 0;
    bool high_reported = false;
    QElapsedTimer cooldown;
    QSet<qint64> scanned_ids;

    ProfileSecretStore *store(const QString &name);
    static bool valid_key(const QString &provider, const QString &key);
    void set_status(const QString &message, const QString &details = {});
    void finish(const QString &message, const QString &details = {});
    void event_request(const QString &mode);
    void sample();
    bool high_load_event(const QJsonObject &data);
    bool prepare(const QString &mode, const QString &task);
    void send(const QString &provider, const QString &key);
    bool valid() const;
    void receive(quint64 id, const QByteArray &json);
    void apply_next();
    void fail(const QString &message);
};
