#ifndef FORADECK_PLUGIN_RUNNER_H
#define FORADECK_PLUGIN_RUNNER_H

#include <functional>
#include <memory>
#include <QByteArray>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QObject>
#include <QProcess>
#include <QStringList>
#include <QTimer>

class PluginRunner final : public QObject {
    Q_OBJECT

public:
    explicit PluginRunner(QObject *parent = nullptr);
    ~PluginRunner() override;

    bool start(const QByteArray &script);
    bool send(const QJsonObject &message);
    void stop();

signals:
    void message(const QJsonObject &message);
    void failed(const QString &reason);
    void ready();

private:
#ifdef Q_OS_LINUX
    friend class PluginJavaScriptTest;
    friend class PluginRunnerTest;
    PluginRunner(QStringList sandbox_launchers, QObject *parent);
    static QStringList launcher_paths(const QString &configured);
    QString sandbox_launcher(const std::function<QString(const QString &)> &resolve = {}) const;
    QStringList sandbox_launchers;
#endif
    struct platform_state;
    struct rate_limit {
        QElapsedTimer window;
        int frames = 0;
        qsizetype bytes = 0;
        bool accept(qsizetype size);
    };

    enum class runner_state { stopped, enclosing, loading, ready };
    runner_state state = runner_state::stopped;
    std::unique_ptr<platform_state> platform;
    QProcess process;
    QTimer watchdog;
    QElapsedTimer deadline;
    QByteArray script_bytes;
    QByteArray input;
    QString ping;
    quint64 sequence = 0;
    quint64 generation = 0;
    rate_limit requests;
    rate_limit replies;

    QString configure_process();
    bool write_frame(const QByteArray &frame);
    void receive();
    void handle_frame(const QJsonObject &message, qsizetype size);
    void check_worker();
    void fail(const QString &reason);
};

#endif
