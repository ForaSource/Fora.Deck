#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <QJsonObject>
#include <QObject>

#include "Heartbeat.h"
#include "ProcessingBudget.h"

class DesktopService;
class QLineEdit;
class QWidget;
class WorkspaceWindowBackend;
struct ui_context;

struct monitor_environment {
    std::function<Heartbeat::system_sample(bool, bool)> sample_system = Heartbeat::sample_system;
    std::function<bool(quint32, quint64, const QString &)> can_control = Heartbeat::can_control;
    std::function<bool(quint32, quint64, const QString &)> terminate_one = Heartbeat::terminate_one;
    std::function<QString(const app_record &)> observation_path;
    std::function<qint64()> elapsed_ms;
    std::function<processing_budget::reading(const QSet<quint32> &, bool, bool)> sample_processing;
};

class SystemMonitor final : public QObject {
    Q_OBJECT

public:
    static SystemMonitor &for_service(DesktopService &service);
    explicit SystemMonitor(DesktopService &service, std::unique_ptr<WorkspaceWindowBackend> backend,
                           monitor_environment environment = {});
    ~SystemMonitor() override;

    QWidget *create_page(QWidget *parent, const ui_context *context = nullptr);
    bool showing_applications() const;
    QLineEdit *visible_filter() const;
    bool set_history_minutes(int minutes);
    void set_observing(bool enabled);
    void refresh(bool include_windows = false);
    // One local aggregate, delivered on the monitor's thread. Does not enable polling or history.
    void sample_processing(const QSet<quint32> &pids, std::function<void(processing_budget::reading)> deliver);
    QJsonObject summary() const;
    QJsonObject running(int offset, int limit, bool include_windows = false, bool include_titles = false) const;
    QJsonObject history(int offset, int limit, bool include_names = false) const;
    QJsonObject window_preview(const QString &window_id) const;

    // The opaque ID must come from a live window list. A true return starts an asynchronous request.
    bool request_action(QString window_id, QString action, QWidget *parent, std::function<bool()> still_allowed,
                        std::function<void(QJsonObject)> completed, std::shared_ptr<std::atomic_bool> authorized = {});
    bool cancel_action(const std::shared_ptr<std::atomic_bool> &authorized);

signals:
    void updated();
    void applications_changed();

private:
    class State;
    std::unique_ptr<State> state;
};
