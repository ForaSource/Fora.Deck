#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <QJsonObject>
#include <QObject>

class DesktopService;
class QLineEdit;
class QWidget;
class WorkspaceWindowBackend;
struct ui_context;

class SystemMonitor final : public QObject {
    Q_OBJECT

public:
    static SystemMonitor &for_service(DesktopService &service);
    explicit SystemMonitor(DesktopService &service, std::unique_ptr<WorkspaceWindowBackend> backend);
    ~SystemMonitor() override;

    QWidget *create_page(QWidget *parent, const ui_context *context = nullptr);
    bool showing_applications() const;
    QLineEdit *visible_filter() const;
    bool set_history_minutes(int minutes);
    void set_observing(bool enabled);
    void refresh(bool include_windows = false);
    QJsonObject summary() const;
    QJsonObject running(int offset, int limit, bool include_windows = false, bool include_titles = false) const;
    QJsonObject history(int offset, int limit, bool include_names = false) const;
    QJsonObject window_preview(const QString &window_id) const;

    // The opaque ID must come from a live window list. A true return starts an asynchronous request.
    bool request_action(QString window_id, QString action, QWidget *parent, std::function<bool()> still_allowed,
                        std::function<void(QJsonObject)> completed, std::shared_ptr<std::atomic_bool> authorized = {});

signals:
    void updated();
    void applications_changed();

private:
    class State;
    std::unique_ptr<State> state;
};
