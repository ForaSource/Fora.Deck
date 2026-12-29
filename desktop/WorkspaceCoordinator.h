#pragma once

#include <functional>
#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QJsonObject>
#include <QObject>
#include <QThreadPool>
#include <QTimer>
#include <QUrl>

#include "OperationTypes.h"
#include "workspace_action.h"
#include "WorkspaceCapture.h"

enum class workspace_step_state {
    pending,
    disabled,
    checking,
    launching,
    waiting,
    positioning,
    opened,
    ready,
    reused,
    positioned,
    unverified,
    skipped,
    failed,
    cancelled
};

enum class workspace_outcome { none, completed, partial, failed, cancelled };

struct workspace_step_report {
    qint64 item_id = 0;
    QString label;
    workspace_step_state state = workspace_step_state::pending;
    QString detail;
    bool reused = false;
    bool requested = false;
    bool opened = false;
    bool activation_failed = false;
    bool placement_requested = false;
    bool placement_attempted = false;
    bool placement_verified = false;
    bool checking_placement = false;
    bool placement_approved = false;
    bool checking_tabs = false;
    bool browser_tabs_unconfirmed = false;
    bool tabs_observed = false;
    bool requires_ready = false;
    bool condition_source = false;
    bool condition_confirmed = false;
    bool condition_invoked = false;
    bool condition_manual = false;
    qint64 condition_ms = -1;
    qsizetype requested_tabs = 0;
    qsizetype confirmed_tabs = 0;
    qint64 started_ms = -1;
    qint64 requested_ms = -1;
    qint64 accepted_ms = -1;
    qint64 window_ms = -1;
    qint64 placement_ms = -1;
    qint64 tabs_ms = -1;
    qint64 duration_ms = 0;
};

struct workspace_window_choice {
    qsizetype step;
    QStringList windows;
    bool allow_fresh;
    bool browser;
};

class WorkspaceCoordinator : public QObject {
    Q_OBJECT
public:
    using launch_token = std::shared_ptr<std::atomic<quint64>>;
    using app_launcher = std::function<quint64(const app_record &, const QString &, bool, quint64, const launch_token &,
                                               const std::optional<workspace_browser_set> &)>;
    using resource_launcher = std::function<bool(const QUrl &)>;

    WorkspaceCoordinator(std::unique_ptr<WorkspaceWindowBackend> backend, app_launcher launch_app,
                         resource_launcher open_resource, int timeout_ms = 12000, QObject *parent = nullptr,
                         int tab_timeout_ms = 30000);
    ~WorkspaceCoordinator() override;

    void check_capabilities();
    static QJsonObject check_resources(const workspace_record &workspace, const QVector<app_record> &applications,
                                       const workspace_desktop &desktop);
    quint64 capture(QVector<app_record> applications);
    quint64 prepare(workspace_record workspace, QVector<app_record> applications, qint64 retry_item_id = 0);
    bool start(quint64 id);
    void set_condition_probe(workspace_probe probe);
    bool awaiting_readiness() const;
    void confirm_readiness(quint64 id, bool ready);
    std::function<bool()> readiness_guard() const;
    QVector<workspace_window_choice> window_choices() const;
    bool choose_windows_automatically(quint64 id);
    bool choose_window(quint64 id, qsizetype step, qsizetype choice);
    bool can_retry(const workspace_record &workspace, qint64 item_id) const;
    bool matches_catalog(const catalog_snapshot &catalog) const;
#ifdef Q_OS_LINUX
    bool matches_desktop_digest(qint64 app_id, const QByteArray &digest) const;
#endif
    bool can_recheck_tabs() const { return !active() && !late_checks.isEmpty(); }
    void recheck_tabs();
    using placement_confirmation = std::function<bool(const workspace_window &, const QString &, const QRect &, bool)>;
    bool can_review_placement(qsizetype step) const;
    void review_placement(qsizetype step, placement_confirmation confirm);
    void cancel();
    void launch_finished(const operation_result &result, qint64 process_id = 0);

    bool active() const { return phase != Phase::idle; }
    bool capturing() const { return capture_id != 0; }
    bool awaiting_confirmation() const { return phase == Phase::confirm; }
    quint64 run_id() const { return generation; }
    qint64 workspace_id() const { return source_workspace.id; }
    const auto &automation_record() const { return automation; }
    QJsonObject diagnostics() const;
    const QString &name() const { return source_workspace.name; }
    const auto &report() const { return steps; }
    const auto &desktop() const { return capabilities; }
    workspace_outcome outcome() const { return final_outcome; }
    qint64 duration_ms() const { return total_duration; }

signals:
    void capabilities_changed();
    void capture_ready(quint64 id, const QVector<workspace_capture_candidate> &candidates);
    void preflight_ready(quint64 id);
    void readiness_requested(quint64 id, const QString &client, int timeout_seconds);
    void started(quint64 id);
    void changed();

private:
    enum class Phase { idle, preflight, confirm, running, verifying };
    struct Entry {
        workspace_item item;
        std::optional<app_record> app;
        QString executable;
        QString issue;
        bool can_reuse = false;
        QString browser_family;
        bool ambiguous_configuration = false;
        bool allow_fresh = false;
        bool launch_fresh = false;
        QVector<workspace_window> candidates;
        std::optional<workspace_window> chosen;
        std::optional<workspace_window> handoff;
        bool needs_choice() const {
            return !candidates.isEmpty() &&
                   !(item.condition && !item.placement && candidates.size() == 1 && !ambiguous_configuration);
        }
    };

    struct BrowserEvidence {
        browser_tab_check before;
        QVector<workspace_window> previous;
        std::optional<workspace_window> forwarded{};
    };
    struct PlacementCheck {
        quint64 id;
        qsizetype step;
        workspace_window window;
        QRect frame;
        QString monitor;
        bool forwarded;
        QDeadlineTimer deadline{2000};
        bool scale_checked = false;
    };
    struct BrowserBatch {
        browser_tab_check before;
        QVector<workspace_window> previous;
        QVector<workspace_window> forwarded;
        QVector<browser_tab_request> requests;
    };
    struct BrowserCheck {
        quint64 id;
        qsizetype step;
        std::shared_ptr<BrowserBatch> batch;
        qsizetype position;
        QString placement;
        QDeadlineTimer deadline;
        QString file{};
        qint64 modified = 0;
        qint64 size = -1;
        qsizetype checked_count = 0;
        QDeadlineTimer reread{0};
        int reread_delay_ms = 500;
        std::optional<qsizetype> matches{};
        bool attempted = false;
        bool observe_only = false;
        std::optional<PlacementCheck> readback{};
    };
    std::optional<BrowserEvidence> browser_evidence;
    qint64 browser_launch_time = 0;
    QVector<std::shared_ptr<BrowserBatch>> browser_batches;
    QVector<BrowserCheck> late_checks;
    std::shared_ptr<BrowserBatch> record_browser_launch(BrowserEvidence evidence);
    void check_browser_tabs(BrowserCheck check);
    void verification_changed();

    struct Readiness {
        qsizetype source;
        workspace_window window;
        workspace_step_state original_state;
        QString original_detail;
        QDeadlineTimer deadline;
        bool confirmed = false;
    };
    std::optional<Readiness> readiness;
    std::optional<workspace_record> automation;
    workspace_probe probe_condition;
    void check_readiness();
    void finish_readiness(bool ready, const QString &message);
    void block_dependent();

    std::shared_ptr<WorkspaceWindowBackend> backend;
    app_launcher launch_app;
    resource_launcher open_resource;
    QThreadPool executor;
    QTimer launch_timer;
    QElapsedTimer step_clock;
    QElapsedTimer run_clock;
    qint64 total_duration = 0;
    workspace_desktop capabilities;
    Phase phase = Phase::idle;
    workspace_outcome final_outcome = workspace_outcome::none;
    workspace_record source_workspace;
    quint64 generation = 0;
    quint64 capture_id = 0;
    quint64 next_capture = 0;
    quint64 launch_request = 0;
    qint64 launched_pid = 0;
    const int timeout_ms;
    const int tab_timeout_ms;
    qsizetype index = 0;
    QVector<Entry> entries;
    QVector<workspace_step_report> steps;
    QVector<workspace_window> previous_windows;
    QRect target_frame;
    workspace_window target_window;
    QString placement_monitor;
    QString placement_note;
    qint64 readiness_started = 0;
    launch_token run_token;
    launch_token request_token;
    bool probing = false;

    template <typename Work, typename Finish> void background(Work work, Finish finish);
    void set_capabilities(workspace_desktop desktop);
    static Entry preflight(workspace_item item, const QVector<app_record> &applications);
    void next();
    void resolve_app(workspace_desktop desktop);
    void wait_for_window();
    void use_window(const workspace_window &window, const workspace_desktop &desktop, bool reuse);
    void verify_placement(PlacementCheck check);
    workspace_outcome completed_outcome() const;
    void complete_step(workspace_step_state state, const QString &detail);
    void finish(workspace_outcome outcome);
    void update_step(workspace_step_state state, const QString &detail);
    bool current(quint64 id, qsizetype step) const;
};

QString workspace_step_text(workspace_step_state state);
QString workspace_outcome_text(workspace_outcome outcome);
QString workspace_item_label(const workspace_item &item, const QVector<app_record> &applications);
QString workspace_launch_profile(const workspace_item &item, const app_record &app);
