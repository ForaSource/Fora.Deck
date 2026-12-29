#include <algorithm>
#include <atomic>
#include <limits>
#include <QApplication>
#include <QCache>
#include <QComboBox>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QGuiApplication>
#include <QHeaderView>
#include <QHideEvent>
#include <QJsonArray>
#include <QLineEdit>
#include <QMenu>
#include <QPointer>
#include <QScrollBar>
#include <QSemaphore>
#include <QShowEvent>
#include <QSlider>
#include <QStackedWidget>
#include <QStandardPaths>
#include <QtConcurrentRun>
#include <QThreadPool>
#include <QTimer>
#include <QTreeWidget>
#include <QUuid>

#include "ActivityHistory.h"
#include "DesktopService.h"
#include "Heartbeat.h"
#include "LibraryViews.h"
#include "PathHelpers.h"
#include "PlatformIntegration.h"
#include "PluginPresentation.h"
#include "ProcessingSensors.h"
#include "ProfileSettings.h"
#include "SelectionButton.h"
#include "system_monitor.h"
#include "UiHelpers.h"
#include "usage_charts.h"
#include "WorkspaceCoordinator.h"

namespace {
using frame = UsageHistory::frame;
using application_load = UsageHistory::application_load;
constexpr auto retention_key = "monitoring/history_minutes";
constexpr auto demand_ms = 30000;

QString message(const char *text) {
    return QCoreApplication::translate("SystemMonitor", text);
}

QString monitored_path(const app_record &record) {
    return Application::target_kind(record) == "desktop" ? record.executable_path : Application::process_path(record);
}

struct monitored_window {
    QString id;
    workspace_window window;
};

bool matches(const workspace_window &selected, const workspace_window &current) {
    return same_workspace_window(selected, current) && selected.title == current.title;
}

bool manageable(const workspace_window &window, const monitor_environment &environment) {
    return window.handle && window.pid > 0 && window.pid <= std::numeric_limits<quint32>::max() &&
           window.process_birth && !window.executable.isEmpty() && !window.title.isEmpty() &&
           environment.can_control(static_cast<quint32>(window.pid), window.process_birth, window.executable);
}

void verify_windows(QVector<workspace_window> &windows, const Heartbeat::system_sample &sample,
                    const monitor_environment &environment) {
    // exec can change the image without changing either PID or birth time between the two snapshots.
    QHash<qint64, const Heartbeat::system_process *> processes;
    processes.reserve(sample.processes.size());
    for (const auto &process : sample.processes) {
        const auto pid = process.sample.pid;
        processes.insert(pid, processes.contains(pid) ? nullptr : &process);
    }
    windows.removeIf([&](const auto &window) {
        const auto *process = processes.value(window.pid);
        return !process || process->sample.start_time != window.process_birth || process->executable.isEmpty() ||
               normalized_path(process->executable) != normalized_path(window.executable) ||
               !manageable(window, environment);
    });
}

struct reading {
    Heartbeat::system_sample sample;
    qint64 timestamp_ms = 0;
    qint64 monotonic_ms = 0;
    QString library_binding;
    QVector<workspace_window> windows;
};

QJsonValue percent(double value) {
    return value < 0 ? QJsonValue{} : QJsonValue(value);
}

QJsonValue bytes(qint64 value) {
    return value < 0 ? QJsonValue{} : QJsonValue(value);
}

QJsonObject summary_json(const frame &sample) {
    return {{"available", sample.available},
            {"timestamp_ms", sample.timestamp_ms},
            {"cpu_percent", percent(sample.cpu_percent)},
            {"memory_bytes", bytes(sample.memory_bytes)},
            {"total_memory_bytes", bytes(sample.total_memory_bytes)},
            {"process_count", qint64(sample.process_count)},
            {"gap", sample.gap},
            {"launches", QJsonArray::fromStringList(sample.launches)}};
}

QJsonObject app_json(const application_load &app) {
    return {{"name", app.name},
            {"process_count", qint64(app.members.size())},
            {"cpu_percent", percent(app.cpu_percent)},
            {"memory_bytes", bytes(app.memory_bytes)}};
}

bool higher(const application_load &a, const application_load &b, bool cpu) {
    if (cpu && a.cpu_percent != b.cpu_percent)
        return a.cpu_percent > b.cpu_percent;
    if (a.memory_bytes != b.memory_bytes)
        return a.memory_bytes > b.memory_bytes;
    if (a.cpu_percent != b.cpu_percent)
        return a.cpu_percent > b.cpu_percent;
    return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
}

QJsonArray leaders(const frame &sample, bool cpu) {
    QVector<const application_load *> rows;
    for (const auto &app : sample.apps)
        if (cpu ? app.cpu_percent >= 0 : app.memory_bytes >= 0)
            rows.append(&app);
    const auto count = qMin<qsizetype>(rows.size(), 5);
    std::partial_sort(rows.begin(), rows.begin() + count, rows.end(),
                      [cpu](const auto *a, const auto *b) { return higher(*a, *b, cpu); });
    QJsonArray result;
    for (qsizetype i = 0; i < count; ++i)
        result.append(app_json(*rows[i]));
    return result;
}

QString cpu_text(double value) {
    return value < 0 ? QStringLiteral("—") : QLocale().toString(value, 'f', 1) + '%';
}

QString memory_text(qint64 value) {
    return value < 0 ? QStringLiteral("—") : QLocale().formattedDataSize(value, 1);
}

QString display_name(QString name) {
    name = name.simplified();
    if (name.endsWith(".exe", Qt::CaseInsensitive) && name.size() > 4)
        name.chop(4);
    return name;
}

struct app_visual {
    QString name;
    QIcon icon;
};

// Fetch icons lazily, so a large catalog cannot evict visible rows while filling the table.
class RunningItem final : public QTreeWidgetItem {
    const LibraryModel &source;
    const qint64 id;

public:
    RunningItem(const LibraryModel &source, qint64 id) : source(source), id(id) {}

    QVariant data(int column, int role) const override {
        const auto row = source.row_for_id(id);
        if (row < 0)
            return {};
        if (column < 2) {
            const auto value = source.index(row, column).data(role);
            return role == Qt::ToolTipRole ? value.toString().toHtmlEscaped() : value;
        }
        if (role == Qt::DisplayRole) {
            const auto &record = source.at(row);
            return column == 2 ? cpu_text(record.cpu_percent) : memory_text(record.memory_bytes);
        }
        return QTreeWidgetItem::data(column, role);
    }
};

class RunningList final : public QTreeWidget {
    void update_columns() {
        const auto unit = qMax(1, fontMetrics().height());
        const auto width = viewport()->width();
        setColumnHidden(1, width < unit * 34);
        header()->setMinimumSectionSize(unit * 5);
        header()->resizeSection(1, qBound(unit * 7, width / 4, unit * 15));
        header()->resizeSection(2, unit * 6);
        header()->resizeSection(3, unit * 8);
        // Keep the name legible alongside the favorite and icon, even at large text scales.
        const auto available = width - columnWidth(1) - columnWidth(2) - columnWidth(3);
        header()->resizeSection(0, qMax(available, unit * 13));
    }

    void resizeEvent(QResizeEvent *event) override {
        QTreeWidget::resizeEvent(event);
        update_columns();
    }

    void changeEvent(QEvent *event) override {
        QTreeWidget::changeEvent(event);
        if (event->type() == QEvent::FontChange)
            update_columns();
    }

public:
    void show_metrics(bool cpu, bool memory) {
        if (isColumnHidden(2) == cpu || isColumnHidden(3) == memory) {
            setColumnHidden(2, !cpu);
            setColumnHidden(3, !memory);
            update_columns();
        }
    }
};

struct executable_info {
    size_t key;
    QString name;
    QImage icon;
    QString theme_icon;
};

QVector<executable_info> read_executables(const QHash<size_t, QString> &paths) {
    QVector<executable_info> results;
    for (auto it = paths.cbegin(); it != paths.cend(); ++it) {
        executable_info info{it.key(), {}, {}, {}};
#ifdef Q_OS_WIN
        try {
            const Application application(filesystem_path(it.value()));
            info.name = display_name(QString::fromUtf8(application.get_file_title()));
            info.icon = desktop_platform::application_icon(it.value());
        } catch (const std::exception &) {
            // Protected processes and executables that vanished still have a usable process name.
        }
#else
        info.name = QFileInfo(it.value()).fileName();
        info.theme_icon = info.name;
        const auto launcher = QStandardPaths::locate(QStandardPaths::ApplicationsLocation, info.name + ".desktop");
        if (!launcher.isEmpty()) {
            try {
                const auto entry = Application::resolve_application(launcher);
                if (normalized_path(entry.executable_path) == normalized_path(it.value())) {
                    info.name = entry.name;
                    info.theme_icon = Application::icon_name(launcher);
                }
            } catch (const std::exception &) {
                // A stale or invalid desktop entry must not hide a running program.
            }
        }
#endif
        results.append(std::move(info));
    }
    return results;
}
}

class SystemMonitor::State {
public:
    class Panel;
    class Observations;

    SystemMonitor &owner;
    DesktopService &service;
    std::unique_ptr<WorkspaceWindowBackend> backend;
    const monitor_environment environment;
    QPointer<QWidget> panel;
    bool viewing = false;
    bool showing_applications = false;
    QHash<size_t, QString> live_paths;
    QTimer timer;
    QTimer demand;
    QElapsedTimer clock;
    QThreadPool pool;
    std::shared_ptr<processing_budget::Sampler> sampler = std::make_shared<processing_budget::Sampler>();
    UsageHistory buffer;
    std::unique_ptr<ActivityHistory> history;
    QString history_library;
    struct shortcut {
        QString name;
        QString path;
    };
    QHash<QString, QVector<shortcut>> history_catalog;
    struct observation_index {
        ActivityHistory::Catalog catalog;
        QHash<QString, QVector<shortcut>> shortcuts;
    };
    QFutureWatcher<observation_index> *indexing = nullptr;
    bool indexed = false;
    quint64 catalog_revision = 0;
    quint64 history_generation = 0;
    bool showing_history = false;
    bool revoke_inherited_consent = false;
    QVector<monitored_window> windows;
    QStringList launches;
    std::shared_ptr<std::atomic_bool> action_pending;
    QPointer<QMessageBox> confirmation;
    std::shared_ptr<std::atomic_bool> confirmation_owner;
    bool observing = false;
    bool sampling = false;
    bool windows_ready = false;
    bool cpu = true;
    bool memory = true;
    quint64 generation = 0;
    quint64 windows_generation = 0;
    qint64 requested_until = 0;
    qint64 windows_until = 0;

    State(SystemMonitor &owner, DesktopService &service, std::unique_ptr<WorkspaceWindowBackend> backend,
          monitor_environment environment)
        : owner(owner), service(service), backend(std::move(backend)), environment(std::move(environment)) {
        clock.start();
        pool.setMaxThreadCount(1);
        timer.setParent(&owner);
        timer.setObjectName("monitor_poll");
        timer.setInterval(UsageHistory::interval_ms);
        demand.setSingleShot(true);
        demand.setTimerType(Qt::PreciseTimer);
    }

    qint64 elapsed_ms() const { return environment.elapsed_ms ? environment.elapsed_ms() : clock.elapsed(); }

    bool active() const {
        return !service.restart_required() &&
               (viewing || observing || buffer.retention() || elapsed_ms() < requested_until);
    }

    bool writable() const {
        return history && service.is_ready() && !service.restart_required() && !service.profile_busy() &&
               !service.settings.property("profile_locked").toBool();
    }

    bool recording() const {
        return writable() && !revoke_inherited_consent && history->status() == ActivityHistory::mode::recording;
    }

    void prepare_observations() {
        if (indexing || !history || (!showing_history && !recording()))
            return;
        indexing = new QFutureWatcher<observation_index>(&owner);
        QObject::connect(indexing, &QFutureWatcher<observation_index>::finished, &owner,
                         [this, revision = catalog_revision] {
                             auto *completed = std::exchange(indexing, nullptr);
                             completed->deleteLater();
                             if (revision != catalog_revision) {
                                 // Coalesce catalog changes while a slow shortcut is resolving.
                                 prepare_observations();
                                 return;
                             }
                             if (!history || (!showing_history && !recording()))
                                 return;
                             auto result = completed->result();
                             history->apply_catalog(std::move(result.catalog));
                             history_catalog = std::move(result.shortcuts);
                             indexed = true;
                             ++catalog_revision;
                             update_timer();
                             emit owner.updated();
                         });
        // Keep slow files off both the GUI thread and the serial window-control executor.
        indexing->setFuture(
            QtConcurrent::run([records = service.model.applications(), resolve = environment.observation_path,
                               catalog = history->prepare_catalog()]() mutable {
                observation_index result{std::move(catalog), {}};
                for (const auto &record : std::as_const(records)) {
#ifdef Q_OS_LINUX
                    const auto path = resolve ? resolve(record) : Application::observation_path(record);
#else
                    const auto path = resolve ? resolve(record) : monitored_path(record);
#endif
                    if (!path.isEmpty())
                        result.shortcuts[result.catalog.add(path)].append(
                            {record.name.isEmpty() ? QFileInfo(path).fileName() : record.name, path});
                }
                return result;
            }));
    }

    void index_observations() {
        history_catalog.clear();
        indexed = false;
        ++catalog_revision;
        ++history_generation;
        prepare_observations();
    }

    void sync_observations(bool catalog_changed) {
        const auto library = service.is_ready() && !service.restart_required() ? service.library_path() : QString{};
        if (history_library != library) {
            ++history_generation;
            history_library = library;
            history.reset();
            if (!library.isEmpty())
                history = std::make_unique<ActivityHistory>(service.settings.fileName(), library);
            // A third-party reset in place can keep the file ID but recreate the
            // first-run state. Check once before the tour can be dismissed. Never
            // revoke a fresh choice on later catalog refreshes in this session.
            revoke_inherited_consent =
                history && service.is_first_run() && history->status() == ActivityHistory::mode::recording;
            catalog_changed = true;
        }
        if (revoke_inherited_consent && writable()) {
            history->set_mode(ActivityHistory::mode::off);
            revoke_inherited_consent = false;
        }
        if (history && !writable()) {
            ++history_generation;
            history->suspend();
        }
        if (catalog_changed)
            index_observations();
        else if (recording() && !indexed)
            prepare_observations();
        update_timer();
        emit owner.updated();
    }

    bool need_windows() const { return viewing || elapsed_ms() < windows_until; }

    bool live_windows() const { return windows_ready && need_windows() && fresh(); }

    bool fresh() const {
        const auto elapsed = QDateTime::currentMSecsSinceEpoch() - buffer.current().timestamp_ms;
        return !service.restart_required() && buffer.current().available && elapsed >= 0 &&
               elapsed <= UsageHistory::stale_ms;
    }

    void mark_launch(const QString &kind) {
        if (active() && !launches.contains(kind))
            launches.append(kind);
    }

    void sync_settings() {
        const auto read_cpu = service.settings.value("monitoring/cpu", true).toBool();
        const auto read_memory = service.settings.value("monitoring/memory", true).toBool();
        const auto retention = service.settings.value(retention_key, 0).toInt();
        // Outstanding work keeps its own counters. A disabled metric cannot reappear after re-enabling it.
        if (service.restart_required() || cpu != read_cpu || memory != read_memory)
            sampler = std::make_shared<processing_budget::Sampler>();
        if (service.restart_required()) {
            buffer = {};
            invalidate();
        } else if (cpu != read_cpu || memory != read_memory) {
            cpu = read_cpu;
            memory = read_memory;
            buffer.disable_metrics(!memory, !cpu);
            ++generation;
        }
        if (!buffer.set_retention(service.restart_required() ? 0 : retention))
            buffer.set_retention(0);
        update_timer();
        emit owner.updated();
    }

    void clear_windows() {
        ++windows_generation;
        windows.clear();
        windows_ready = false;
        if (action_pending)
            action_pending->store(false);
        if (confirmation)
            confirmation->reject();
    }

    void invalidate() {
        ++generation;
        live_paths.clear();
        launches.clear();
        clear_windows();
    }

    void update_demand() {
        const auto now = elapsed_ms();
        if (now >= windows_until) {
            windows_until = 0;
            if (!viewing)
                clear_windows();
        }
        const auto next = windows_until ? windows_until : requested_until;
        if (now < next)
            demand.start(static_cast<int>(qMin<qint64>(demand_ms, next - now)));
        else
            demand.stop();
    }

    void update_timer() {
        if (!viewing)
            live_paths.clear();
        update_demand();
        if (!active() && !buffer.retention()) {
            buffer = {};
            invalidate();
        }
        if (!active() && !(recording() && indexed)) {
            timer.stop();
            return;
        }
        const bool start = !timer.isActive();
        if (start)
            timer.start();
        if (!sampling && (start || (active() && (!fresh() || (need_windows() && !windows_ready)))))
            poll();
    }

    void poll() {
        if (!active() && !(recording() && indexed)) {
            update_timer();
            return;
        }
        if (sampling) {
            if (!fresh())
                emit owner.updated();
            return;
        }
        sampling = true;
        const auto live = active();
        const auto collect_windows = live && need_windows();
        const auto record = recording() && indexed;
        const auto pending_events = std::exchange(launches, {});
        auto *watcher = new QFutureWatcher<reading>(&owner);
        QObject::connect(
            watcher, &QFutureWatcher<reading>::finished, &owner,
            [this, watcher, current = generation, collect_windows, pending_events, live, record,
             selected_history = history_generation, selected_windows = windows_generation] {
                watcher->deleteLater();
                sampling = false;
                const auto result = watcher->result();
                if (record && selected_history == history_generation && recording())
                    history->append(result.sample, result.timestamp_ms, result.monotonic_ms, result.library_binding);
                if (!live || current != generation || !active()) {
                    update_timer();
                    emit owner.updated();
                    return;
                }
                buffer.append(result.sample, result.timestamp_ms, result.monotonic_ms, pending_events);
                live_paths.clear();
                if (viewing)
                    for (const auto &process : result.sample.processes)
                        if (!process.executable.isEmpty())
                            live_paths.insert(qHash(normalized_path(process.executable)), process.executable);
                windows_ready = collect_windows && selected_windows == windows_generation && need_windows() && fresh();
                QVector<monitored_window> next;
                if (windows_ready) {
                    for (const auto &window : result.windows) {
                        const auto previous = std::ranges::find_if(
                            windows, [&](const auto &entry) { return matches(entry.window, window); });
                        const auto id = previous == windows.cend() ? QUuid::createUuid().toString(QUuid::WithoutBraces)
                                                                   : previous->id;
                        next.append({id, window});
                    }
                }
                windows = std::move(next);
                emit owner.updated();
            });
        watcher->setFuture(
            QtConcurrent::run(&pool, [this, collect_windows, sampler = sampler, with_memory = live && memory,
                                      with_cpu = live && cpu, library = record ? history_library : QString{}] {
                reading result;
                result.timestamp_ms = QDateTime::currentMSecsSinceEpoch();
                result.monotonic_ms = elapsed_ms();
                result.sample = environment.sample_system(with_memory, with_cpu);
                if (with_memory || with_cpu)
                    sampler->observe(result.sample, result.timestamp_ms, result.monotonic_ms, with_memory, with_cpu);
                if (collect_windows && result.sample.available) {
                    result.windows = backend->monitor_windows();
                    verify_windows(result.windows, result.sample, environment);
                }
                if (!library.isEmpty())
                    result.library_binding = ActivityHistory::library_binding(library);
                return result;
            }));
    }

    QVector<const monitored_window *> for_app(const application_load &app) const {
        QVector<const monitored_window *> matches;
        for (const auto &entry : windows)
            if (std::ranges::any_of(app.members, [&](const auto &member) {
                    return member.pid == entry.window.pid && member.start_time == entry.window.process_birth;
                }))
                matches.append(&entry);
        return matches;
    }
};

SystemMonitor &SystemMonitor::for_service(DesktopService &service) {
    if (auto *existing = service.findChild<SystemMonitor *>(QString{}, Qt::FindDirectChildrenOnly))
        return *existing;
    return *new SystemMonitor(service, make_workspace_window_backend(QGuiApplication::platformName()));
}

SystemMonitor::SystemMonitor(DesktopService &service, std::unique_ptr<WorkspaceWindowBackend> backend,
                             monitor_environment environment)
    : QObject(&service), state(std::make_unique<State>(*this, service, std::move(backend), std::move(environment))) {
    connect(&state->timer, &QTimer::timeout, this, [this] { state->poll(); });
    connect(&state->demand, &QTimer::timeout, this, [this] {
        state->update_timer();
        emit updated();
    });
    connect(&service, &DesktopService::appearance_changed, this, [this] { state->sync_settings(); });
    connect(&service, &DesktopService::profile_state_changed, this, [this] {
        state->sync_observations(false);
        if (state->service.restart_required())
            state->sync_settings();
    });
    connect(&service, &DesktopService::catalog_changed, this, [this] { state->sync_observations(true); });
    connect(&service.workspace_runs(), &WorkspaceCoordinator::started, this,
            [this] { state->mark_launch("workspace"); });
    connect(&service, &DesktopService::operation_changed, this, [this](const operation_result &result) {
        if (result.state != operation_state::loading)
            return;
        if (result.operation == "launch")
            state->mark_launch("application");
        if (result.operation == "run_scenario")
            state->mark_launch("scenario");
        if (result.operation == "library") {
            state->buffer = {};
            state->sampler = std::make_shared<processing_budget::Sampler>();
            state->invalidate();
            state->sync_settings();
        }
    });
    state->sync_observations(true);
    state->sync_settings();
}

SystemMonitor::~SystemMonitor() {
    if (state->action_pending) {
        state->action_pending->store(false);
        state->action_pending.reset();
    }
    if (state->confirmation) {
        disconnect(state->confirmation, nullptr, this, nullptr);
        state->confirmation->reject();
    }
    state->pool.waitForDone();
    if (state->panel) {
        disconnect(state->panel, nullptr, this, nullptr);
        delete state->panel.data();
    }
}

bool SystemMonitor::set_history_minutes(int minutes) {
    auto &service = state->service;
    if (service.restart_required() || service.profile_busy() || service.settings.property("profile_locked").toBool() ||
        !UsageHistory::valid_retention(minutes) ||
        !profile_settings::apply_changes(service.settings, {{retention_key, minutes}}))
        return false;
    state->buffer.set_retention(minutes);
    state->update_timer();
    emit updated();
    return true;
}

void SystemMonitor::set_observing(bool enabled) {
    state->observing = enabled;
    state->update_timer();
}

void SystemMonitor::refresh(bool include_windows) {
    // Drop an expired snapshot before extending the demand, even if its timeout is still queued.
    state->update_demand();
    state->requested_until = state->elapsed_ms() + demand_ms;
    if (include_windows)
        state->windows_until = state->requested_until;
    state->update_timer();
}

void SystemMonitor::sample_processing(const QSet<quint32> &pids,
                                      std::function<void(processing_budget::reading)> deliver) {
    if (!deliver)
        return;
    if (state->service.restart_required()) {
        QTimer::singleShot(0, this, [deliver = std::move(deliver)] { deliver({}); });
        return;
    }
    const auto sampler = state->sampler;
    auto *watcher = new QFutureWatcher<processing_budget::reading>(this);
    connect(watcher, &QFutureWatcher<processing_budget::reading>::finished, this,
            [this, watcher, sampler, started = QDateTime::currentMSecsSinceEpoch(), deliver = std::move(deliver)] {
                watcher->deleteLater();
                const auto age = QDateTime::currentMSecsSinceEpoch() - started;
                if (state->service.restart_required() || state->sampler != sampler || age < 0 ||
                    age > UsageHistory::stale_ms)
                    deliver({});
                else
                    deliver(watcher->result());
            });
    // The same serial pool updates the private cache in poll() and drains before State is destroyed.
    watcher->setFuture(
        QtConcurrent::run(&state->pool, [s = state.get(), pids, sampler, memory = state->memory, cpu = state->cpu] {
            if (s->environment.sample_processing)
                return s->environment.sample_processing(pids, memory, cpu);
            return sampler->sample(pids, memory, cpu, s->elapsed_ms());
        }));
}

QJsonObject SystemMonitor::summary() const {
    auto result = summary_json(state->fresh() ? state->buffer.current() : frame{});
    result.insert("history_minutes", state->buffer.retention());
    return result;
}

QJsonObject SystemMonitor::running(int offset, int limit, bool include_windows, bool include_titles) const {
    auto result = summary();
    QJsonArray apps;
    const auto ready = state->fresh();
    const auto &current = state->buffer.current();
    const auto count = ready ? current.apps.size() : 0;
    const auto first = std::clamp(qsizetype(offset), qsizetype(0), count);
    const auto last = qMin(count, first + qBound(0, limit, 100));
    const auto show_windows = include_windows && ready && state->live_windows();
    if (include_windows)
        result.insert("windows_ready", show_windows);
    for (qsizetype index = first; index < last; ++index) {
        const auto &app = current.apps[index];
        auto record = app_json(app);
        if (show_windows) {
            QJsonArray windows;
            for (const auto *entry : state->for_app(app)) {
                QJsonObject target{{"window_id", entry->id},
                                   {"unresponsive", entry->window.unresponsive ? QJsonValue(*entry->window.unresponsive)
                                                                               : QJsonValue{}}};
                if (include_titles)
                    target.insert("title", entry->window.title.left(512));
                windows.append(target);
            }
            record.insert("windows", windows);
        }
        apps.append(record);
    }
    result.insert("offset", qint64(first));
    result.insert("total", qint64(count));
    result.insert("apps", apps);
    return result;
}

QJsonObject SystemMonitor::window_preview(const QString &window_id) const {
    if (!state->live_windows())
        return {};
    const auto entry = std::ranges::find(std::as_const(state->windows), window_id, &monitored_window::id);
    if (entry == state->windows.cend())
        return {};
    const auto &target = entry->window;
    return {{"application", QFileInfo(target.executable).fileName()}, {"pid", target.pid}, {"title", target.title}};
}

QJsonObject SystemMonitor::history(int offset, int limit, bool include_names) const {
    const auto &frames = state->buffer.frames();
    const auto size = state->service.restart_required() ? 0 : static_cast<int>(frames.size());
    const auto first = qBound(0, offset, size);
    const auto last = qMin(size, first + qBound(0, limit, 60));
    QJsonArray samples;
    for (int i = first; i < last; ++i) {
        const auto &sample = frames[size - 1 - i];
        auto entry = summary_json(sample);
        if (include_names) {
            entry.insert("top_cpu", leaders(sample, true));
            entry.insert("top_memory", leaders(sample, false));
        }
        samples.append(entry);
    }
    return {{"history_minutes", state->buffer.retention()}, {"total", size}, {"offset", first}, {"samples", samples}};
}

bool SystemMonitor::cancel_action(const std::shared_ptr<std::atomic_bool> &authorized) {
    if (!authorized || authorized != state->confirmation_owner || !state->confirmation)
        return false;
    state->confirmation->reject();
    return true;
}

bool SystemMonitor::request_action(QString window_id, QString action, QWidget *parent,
                                   std::function<bool()> still_allowed, std::function<void(QJsonObject)> completed,
                                   std::shared_ptr<std::atomic_bool> authorized) {
    if (!parent || !completed || !still_allowed || !still_allowed() || !state->live_windows() ||
        state->action_pending || state->service.profile_busy() ||
        (action != "activate" && action != "close" && action != "terminate"))
        return false;
    const auto selected = std::ranges::find(state->windows, window_id, &monitored_window::id);
    if (selected == state->windows.cend())
        return false;
    const auto target = selected->window;
    QVector<workspace_window> affected;
    for (const auto &entry : std::as_const(state->windows))
        if (entry.window.pid == target.pid && entry.window.process_birth == target.process_birth)
            affected.append(entry.window);
    const auto current = std::make_shared<std::atomic_bool>(true);
    state->action_pending = current;
    const auto finish = [this, current, action, window_id, completed](const QString &status, QJsonObject extra = {}) {
        if (state->action_pending != current)
            return;
        current->store(false);
        state->action_pending.reset();
        state->confirmation.clear();
        state->confirmation_owner.reset();
        extra.insert("status", status);
        extra.insert("action", action);
        extra.insert("window_id", window_id);
        emit updated();
        completed(extra);
    };
    const auto allowed = [this, current, parent = QPointer<QWidget>(parent), still_allowed, window_id] {
        return current->load() && parent && state->live_windows() && !state->service.profile_busy() &&
               std::ranges::find(state->windows, window_id, &monitored_window::id) != state->windows.cend() &&
               still_allowed();
    };
    const auto dispatch = [this, current, allowed, finish, action, target, affected, authorized] {
        if (!allowed()) {
            finish("denied");
            return;
        }
        auto *watcher = new QFutureWatcher<QString>(this);
        connect(watcher, &QFutureWatcher<QString>::finished, this, [this, watcher, action, target, finish] {
            watcher->deleteLater();
            const auto outcome = watcher->result();
            if (outcome != "accepted" || action == "activate") {
                finish(outcome);
                return;
            }
            // WM_CLOSE can lead to a save prompt or a hidden tray window. Both differ from a process exit.
            QTimer::singleShot(500, this, [this, action, target, finish] {
                auto *check = new QFutureWatcher<QJsonObject>(this);
                connect(check, &QFutureWatcher<QJsonObject>::finished, this, [this, check, finish] {
                    check->deleteLater();
                    state->poll();
                    finish("accepted", check->result());
                });
                check->setFuture(QtConcurrent::run(&state->pool, [this, action, target] {
                    const auto visible = state->backend->monitor_windows();
                    QJsonObject result{{"window_still_visible", std::ranges::any_of(visible, [&](const auto &value) {
                                            return same_workspace_window(target, value);
                                        })}};
                    if (action == "terminate") {
                        const auto snapshot = state->environment.sample_system(false, false);
                        if (snapshot.available)
                            result.insert(
                                "process_still_running", std::ranges::any_of(snapshot.processes, [&](const auto &item) {
                                    return item.sample.pid == target.pid &&
                                           (!item.sample.start_time || item.sample.start_time == target.process_birth);
                                }));
                    }
                    return result;
                }));
            });
        });
        watcher->setFuture(QtConcurrent::run(
            &state->pool, [this, current, allowed, target, action, affected, authorized]() -> QString {
                if (!current->load() || !manageable(target, state->environment))
                    return "stale";
                const auto unchanged = [&] {
                    const auto visible = state->backend->monitor_windows();
                    if (std::ranges::none_of(visible, [&](const auto &value) { return matches(target, value); }))
                        return false;
                    if (action != "terminate")
                        return true;
                    qsizetype count = 0;
                    for (const auto &window : visible) {
                        if (window.pid != target.pid)
                            continue;
                        if (std::ranges::none_of(affected, [&](const auto &value) { return matches(value, window); }))
                            return false;
                        ++count;
                    }
                    return count == affected.size();
                };
                if (!unchanged())
                    return "stale";

                // Re-evaluate the GUI-owned permission after slow OS queries, immediately before dispatch.
                const auto approval = std::make_shared<QSemaphore>();
                const auto approved = std::make_shared<std::atomic_bool>(false);
                QMetaObject::invokeMethod(
                    this,
                    [allowed, approval, approved] {
                        approved->store(allowed());
                        approval->release();
                    },
                    Qt::QueuedConnection);
                if (!approval->tryAcquire(1, 1500) || !approved->load() || !current->load() ||
                    (authorized && !authorized->load()))
                    return "denied";
                if (action == "activate")
                    return state->backend->activate_monitored(target) ? "accepted" : "failed";
                if (action == "close")
                    return state->backend->request_close(target) ? "accepted" : "failed";
                // The user may close one document or open a sibling while the UI grants permission.
                if (!unchanged() || !current->load())
                    return "stale";
                if (authorized && !authorized->load())
                    return "denied";
                return state->environment.terminate_one(static_cast<quint32>(target.pid), target.process_birth,
                                                        target.executable)
                           ? "accepted"
                           : "failed";
            }));
    };
    if (action != "terminate") {
        dispatch();
        return true;
    }

    auto *prompt = new QMessageBox(
        QMessageBox::Warning, message("Force quit this application?"),
        message("Force quit %1? This affects %2 open window(s), including “%3”. Unsaved work may be lost.")
            .arg(QFileInfo(target.executable).fileName(), QString::number(affected.size()), target.title),
        QMessageBox::Yes | QMessageBox::Cancel, parent);
    prompt->setDetailedText(message("PID %1").arg(target.pid));
    prompt->setAttribute(Qt::WA_DeleteOnClose);
    prompt->setObjectName("monitor_confirm_termination");
    prompt->setProperty("foradeckPluginProtected", true);
    prompt->setTextFormat(Qt::PlainText);
    prompt->button(QMessageBox::Yes)->setText(message("Force quit"));
    prompt->button(QMessageBox::Cancel)->setText(message("Cancel"));
    prompt->setDefaultButton(QMessageBox::Cancel);
    prompt->setEscapeButton(QMessageBox::Cancel);
    state->confirmation = prompt;
    state->confirmation_owner = std::move(authorized);
    const auto answered = std::make_shared<bool>(false);
    connect(prompt, &QDialog::finished, this, [this, dispatch, finish, answered](int choice) {
        *answered = true;
        state->confirmation.clear();
        state->confirmation_owner.reset();
        if (choice == QMessageBox::Yes)
            dispatch();
        else
            finish("cancelled");
    });
    connect(prompt, &QObject::destroyed, this, [finish, answered] {
        if (!*answered)
            finish("cancelled");
    });
    prompt->open();
    return true;
}

class SystemMonitor::State::Observations final : public QWidget {
    using mode = ActivityHistory::mode;
    State &model;
    QLabel *summary = ui_helpers::label({}, "caption");
    QLabel *matches = ui_helpers::label({}, "muted");
    QPushButton *toggle = ui_helpers::button({}, "primary");
    QPushButton *pause = ui_helpers::button({});
    QPushButton *clear = ui_helpers::button(message("Clear observations"), "quiet");
    QPushButton *exclude = ui_helpers::button({});
    QLineEdit *filter = new QLineEdit;
    QTreeWidget *apps = new QTreeWidget;
    QTreeWidget *periods = new QTreeWidget;
    quint64 revision = 0;
    quint64 catalog_revision = 0;

    static QString instant(qint64 timestamp) {
        return timestamp ? QDateTime::fromMSecsSinceEpoch(timestamp).toString("yyyy-MM-dd hh:mm:ss")
                         : QStringLiteral("—");
    }

    static QString gap(qint64 milliseconds) {
        if (milliseconds < 0)
            return message("Clock changed");
        const auto seconds = milliseconds / 1000;
        return QString("%1:%2:%3")
            .arg(seconds / 3600, 2, 10, QChar('0'))
            .arg(seconds / 60 % 60, 2, 10, QChar('0'))
            .arg(seconds % 60, 2, 10, QChar('0'));
    }

    QString selected() const {
        return apps->currentItem() ? apps->currentItem()->data(0, Qt::UserRole).toString() : QString{};
    }

    void update_action() {
        const auto path = selected();
        exclude->setText(model.history && model.history->excluded(path) ? message("Include application")
                                                                        : message("Exclude application"));
        exclude->setEnabled(model.writable() && !model.history->failed() && !path.isEmpty());
    }

    void show_apps() {
        if (!isVisible() || !model.history)
            return;
        const auto &history = *model.history;
        revision = history.revision();
        catalog_revision = model.catalog_revision;
        const auto focused = selected();
        const auto query = filter->text().trimmed();
        const auto &catalog = model.history_catalog;
        struct application {
            QString path;
            QString name;
            ActivityHistory::counts total;
        };
        QVector<application> found;
        for (auto it = catalog.cbegin(); it != catalog.cend(); ++it) {
            const auto &shortcuts = it.value();
            const auto match = std::ranges::find_if(shortcuts, [&](const shortcut &entry) {
                return query.isEmpty() || entry.name.contains(query, Qt::CaseInsensitive) ||
                       entry.path.contains(query, Qt::CaseInsensitive) || it.key().contains(query, Qt::CaseInsensitive);
            });
            if (match != shortcuts.cend())
                found.append({it.key(), match->name, history.observed(it.key())});
        }
        // Keep the widget count bounded even on a large catalog. Filter all
        // entries first so an exclusion can be made for any application.
        const auto count = qMin<qsizetype>(found.size(), 200);
        std::partial_sort(found.begin(), found.begin() + count, found.end(), [](const auto &a, const auto &b) {
            if (a.total.last_start_ms != b.total.last_start_ms)
                return a.total.last_start_ms > b.total.last_start_ms;
            const auto order = a.name.compare(b.name, Qt::CaseInsensitive);
            return order ? order < 0 : a.path < b.path;
        });
        const QSignalBlocker blocked(apps);
        apps->clear();
        for (qsizetype i = 0; i < count; ++i) {
            const auto &app = found[i];
            const auto starts = history.excluded(app.path) ? message("Excluded") : QString::number(app.total.starts);
            auto *item = new QTreeWidgetItem(apps, {app.name, starts, instant(app.total.last_start_ms)});
            item->setData(0, Qt::UserRole, app.path);
            item->setToolTip(0, QDir::toNativeSeparators(app.path).toHtmlEscaped());
            if (focused == app.path)
                apps->setCurrentItem(item);
        }
        matches->setText(found.isEmpty()
                             ? message("No matching library applications with a known executable.")
                             : message("Showing %1 of %2 executables. Shortcuts to the same program share a count.")
                                   .arg(count)
                                   .arg(found.size()));
        update_action();
    }

    void render() {
        if (!isVisible())
            return;
        if (!model.history) {
            setEnabled(false);
            apps->clear();
            periods->clear();
            matches->clear();
            summary->setText(message("Open a library to manage observations."));
            return;
        }
        setEnabled(true);
        const auto &history = *model.history;
        const auto &spans = history.periods();
        const bool available = model.writable() && !history.failed();
        toggle->setEnabled(available);
        toggle->setText(history.status() == mode::off ? message("Enable observations") : message("Turn off"));
        pause->setVisible(history.status() != mode::off);
        pause->setEnabled(available);
        pause->setText(history.status() == mode::paused ? message("Resume") : message("Pause"));
        clear->setEnabled(model.writable() && history.library_available() && !history.in_use() &&
                          (history.failed() || !spans.isEmpty()));
        const auto state =
            history.in_use()
                ? message("Another instance is using these observations. Reopen the library after it closes.")
            : !history.library_available()
                ? message("The library changed or is unavailable. Reopen it to manage observations.")
            : history.failed()  ? message("Local observations are unavailable. Clear observations to reset.")
            : !model.writable() ? message("Waiting for the profile.")
            : history.status() == mode::off    ? message("Observations off")
            : history.status() == mode::paused ? message("Observations paused")
                                               : message("Observations on");
        summary->setText(state + " · " +
                         (spans.isEmpty() ? message("No readings yet.")
                                          : message("Since %1 · Last reading %2")
                                                .arg(instant(spans.front().begin_ms), instant(spans.back().end_ms))));
        if (revision != history.revision() || catalog_revision != model.catalog_revision)
            show_apps();
        update_action();
        const auto rows = qMin<qsizetype>(spans.size(), 100);
        if (periods->topLevelItemCount() != rows)
            periods->clear();
        for (int i = 0; i < rows; ++i) {
            const auto index = spans.size() - i - 1;
            const auto &span = spans[index];
            auto *item = periods->topLevelItem(i);
            if (!item)
                item = new QTreeWidgetItem(periods);
            item->setText(0, instant(span.begin_ms));
            item->setText(1, instant(span.end_ms));
            item->setText(2, index ? gap(span.begin_ms - spans[index - 1].end_ms) : QStringLiteral("—"));
        }
    }

    void changed(bool ok) {
        ++model.history_generation;
        if (!ok)
            model.service.notify(message("Could not save local observations."));
        model.update_timer();
        emit model.owner.updated();
    }

    void showEvent(QShowEvent *event) override {
        QWidget::showEvent(event);
        model.showing_history = true;
        model.index_observations();
        render();
        filter->setFocus();
    }

    void hideEvent(QHideEvent *event) override {
        model.showing_history = false;
        apps->clear();
        periods->clear();
        QWidget::hideEvent(event);
    }

public:
    explicit Observations(State &state) : model(state) {
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(ui_helpers::label(
            message("Count new instances of library apps, including starts outside Fora.Deck. Already running apps and "
                    "starts during gaps are skipped. The launch source is unknown."),
            "caption"));
        layout->addWidget(ui_helpers::label(message("Stored only on this device. No window titles, messages or command "
                                                    "lines. Turning off keeps saved counts."),
                                            "muted"));
        summary->setObjectName("observation_summary");
        layout->addWidget(summary);
        toggle->setObjectName("observation_toggle");
        pause->setObjectName("observation_pause");
        clear->setObjectName("observation_clear");
        exclude->setObjectName("observation_exclude");
        ui_helpers::settings_actions(layout, {toggle, pause, clear});
        filter->setObjectName("observation_filter");
        filter->setPlaceholderText(message("Find a library app or executable"));
        filter->setAccessibleName(filter->placeholderText());
        filter->setClearButtonEnabled(true);
        auto *search = new ui_helpers::AdaptiveToolbar;
        search->addWidget(filter, 1);
        search->addWidget(exclude);
        layout->addLayout(search);
        apps->setObjectName("observation_apps");
        apps->setHeaderLabels({message("Application"), message("Observed starts"), message("Latest start seen")});
        periods->setObjectName("observation_periods");
        periods->setHeaderLabels({message("From"), message("To"), message("Gap before (h:mm:ss)")});
        for (auto *tree : {apps, periods}) {
            tree->setProperty("workspace_table", true);
            tree->setRootIsDecorated(false);
            tree->setUniformRowHeights(true);
            tree->header()->setStretchLastSection(false);
            tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
            tree->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
            tree->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
        }
        apps->setMinimumHeight(130);
        periods->setMinimumHeight(90);
        layout->addWidget(apps, 2);
        layout->addWidget(matches);
        layout->addWidget(ui_helpers::label(message("Observation periods · latest 100"), "caption"));
        layout->addWidget(periods, 1);
        connect(&model.owner, &SystemMonitor::updated, this, [this] { render(); });
        connect(filter, &QLineEdit::textChanged, this, [this] { show_apps(); });
        connect(apps, &QTreeWidget::itemSelectionChanged, this, [this] { update_action(); });
        connect(toggle, &QPushButton::clicked, this, [this] {
            if (model.writable())
                changed(model.history->set_mode(model.history->status() == mode::off ? mode::recording : mode::off));
        });
        connect(pause, &QPushButton::clicked, this, [this] {
            if (model.writable() && model.history->status() != mode::off)
                changed(
                    model.history->set_mode(model.history->status() == mode::paused ? mode::recording : mode::paused));
        });
        connect(clear, &QPushButton::clicked, this, [this] {
            const auto current = model.history_generation;
            if (model.writable() &&
                ui_helpers::confirm(this, message("Clear observations"),
                                    message("Clear observed starts and observation periods? Application exclusions and "
                                            "the library open counter are kept."),
                                    message("Clear")) &&
                current == model.history_generation && model.writable())
                changed(model.history->clear());
        });
        connect(exclude, &QPushButton::clicked, this, [this] {
            if (!model.writable())
                return;
            const auto path = selected();
            if (path.isEmpty())
                return;
            const auto current = model.history_generation;
            const bool remove = !model.history->excluded(path);
            if (remove && model.history->observed(path).starts &&
                !ui_helpers::confirm(
                    this, message("Exclude application"),
                    message("Stop observing %1 and clear its observed starts?").arg(apps->currentItem()->text(0)),
                    message("Exclude")))
                return;
            if (current == model.history_generation && model.writable() && model.history_catalog.contains(path))
                changed(model.history->set_excluded(path, remove));
        });
    }
};

class SystemMonitor::State::Panel final : public QWidget {
    State &model;
    UsageCharts *charts = new UsageCharts(UsageCharts::scope::system);
    QCache<size_t, app_visual> visuals{512};
    QHash<size_t, qint64> catalog;
    QFutureWatcher<QVector<executable_info>> lookup;
    quint64 lookup_generation = 0;
    QTimer icon_update;
    QLabel *when = ui_helpers::label({}, "muted");
    QComboBox *retention = new QComboBox;
    QPushButton *observations = ui_helpers::button(message("Observed starts"));
    QSlider *timeline = new QSlider(Qt::Horizontal);
    QPushButton *peak = ui_helpers::button(message("Peak"));
    QPushButton *launch = ui_helpers::button(message("Last launch"));
    QPushButton *live = ui_helpers::button(message("Live"));
    SelectionButton *library = new SelectionButton(QCoreApplication::translate("Fora.Deck", "Applications"));
    SelectionButton *processes = new SelectionButton(message("All processes"));
    QLineEdit *filter = new QLineEdit;
    QPushButton *cpu = ui_helpers::button(message("CPU"));
    QPushButton *memory = ui_helpers::button(message("Memory"));
    LibraryFilter running;
    RunningList *applications = new RunningList;
    QWidget *application_actions = new QWidget;
    QLabel *count = ui_helpers::label({}, "muted");
    QTreeWidget *table = new QTreeWidget;
    QPushButton *activate = ui_helpers::button(message("Switch to"), "primary");
    QPushButton *close_window = ui_helpers::button(message("Close window"));
    QPushButton *terminate = ui_helpers::button(message("Force quit"), "quiet");
    qint64 selected_time = 0;
    bool sort_cpu = true;
    bool all_processes = false;

    void show_applications(bool visible) {
        if (model.showing_applications == visible)
            return;
        model.showing_applications = visible;
        emit model.owner.applications_changed();
    }

    void select_application() {
        if (!model.showing_applications)
            return;
        const auto *selected = applications->selectedItems().value(0);
        const auto id = selected ? selected->data(0, LibraryModel::id_role).toLongLong() : 0;
        model.service.select_applications(id ? QVector<qint64>{id} : QVector<qint64>{});
        model.service.select(id);
    }

    void render_applications() {
        if (running.text() != filter->text())
            running.set_query(filter->text());
        const auto &source = model.service.model;
        QVector<int> rows;
        rows.reserve(running.rowCount());
        for (int i = 0; i < running.rowCount(); ++i)
            rows.append(running.mapToSource(running.index(i, 0)).row());
        if (model.cpu || model.memory)
            std::ranges::stable_sort(rows, [&](int left, int right) {
                const auto &a = source.at(left);
                const auto &b = source.at(right);
                return sort_cpu ? a.cpu_percent > b.cpu_percent : a.memory_bytes > b.memory_bytes;
            });
        const auto scroll = applications->verticalScrollBar()->value();
        const QSignalBlocker block(applications);
        applications->setUpdatesEnabled(false);
        applications->show_metrics(model.cpu, model.memory);
        QTreeWidgetItem *selected = nullptr;
        int index = 0;
        for (const int row : std::as_const(rows)) {
            const auto &record = source.at(row);
            auto *entry = applications->topLevelItem(index);
            if (!entry || entry->data(0, LibraryModel::id_role).toLongLong() != record.id) {
                if (entry)
                    delete applications->takeTopLevelItem(index);
                entry = new RunningItem(source, record.id);
                applications->insertTopLevelItem(index, entry);
            }
            if (record.id == model.service.selection())
                selected = entry;
            ++index;
        }
        while (applications->topLevelItemCount() > index)
            delete applications->takeTopLevelItem(applications->topLevelItemCount() - 1);
        const auto target = selected ? selected : applications->topLevelItem(0);
        if (target && (target != applications->currentItem() || !target->isSelected()))
            applications->setCurrentItem(target);
        applications->verticalScrollBar()->setValue(scroll);
        applications->setUpdatesEnabled(true);
        select_application();
    }

    void index_catalog() {
        catalog.clear();
        for (const auto &record : model.service.model.applications()) {
            const auto path = monitored_path(record);
            if (path.isEmpty())
                continue;
            const auto key = qHash(normalized_path(path));
            if (!catalog.contains(key))
                catalog.insert(key, record.id);
        }
    }

    void load_visuals() {
        if (lookup.isRunning())
            return;
        QHash<size_t, QString> missing;
        qsizetype considered = 0;
        for (const auto &app : model.buffer.current().apps) {
            const auto key = app.executable_hash;
            if (catalog.contains(key) || !model.live_paths.contains(key))
                continue;
            // Do not cycle through evicted entries on systems with more programs than cache slots.
            if (++considered > visuals.maxCost())
                break;
            if (visuals.contains(key))
                continue;
            const auto path = model.live_paths.value(key);
            if (path.startsWith("//") || path.startsWith(QStringLiteral("\\\\")))
                continue;
            missing.insert(key, path);
            if (missing.size() >= 32)
                break;
        }
        if (missing.isEmpty())
            return;
        lookup_generation = model.generation;
        lookup.setFuture(QtConcurrent::run(read_executables, std::move(missing)));
    }

    void showEvent(QShowEvent *event) override {
        QWidget::showEvent(event);
        model.viewing = !observations->isChecked();
        index_catalog();
        model.update_timer();
        render();
        if (model.viewing)
            filter->setFocus();
    }

    void clear_readings() {
        show_applications(false);
        table->clear();
        applications->clear();
        selected_time = 0;
        if (!model.buffer.retention())
            visuals.clear();
    }

    void hideEvent(QHideEvent *event) override {
        model.viewing = false;
        clear_readings();
        model.update_timer();
        QWidget::hideEvent(event);
    }

    void select_time(qint64 timestamp) {
        selected_time = timestamp;
        render();
    }

    QString selected_window() const {
        const auto *selected = table->currentItem();
        return model.viewing && !model.showing_applications && selected && selected->parent() && selected->isSelected()
                   ? selected->data(0, Qt::UserRole).toString()
                   : QString{};
    }

    void update_actions() {
        const auto enabled = !selected_time && model.fresh() && model.windows_ready && !model.action_pending &&
                             !selected_window().isEmpty();
        activate->setEnabled(enabled);
        close_window->setEnabled(enabled);
        terminate->setEnabled(enabled);
    }

    void perform(const QString &action) {
        const auto id = selected_window();
        if (selected_time || id.isEmpty())
            return;
        const QPointer<Panel> self(this);
        const auto allowed = [self, id] {
            return self && self->isVisible() && !self->selected_time && self->selected_window() == id;
        };
        const auto complete = [self](const QJsonObject &result) {
            if (!self)
                return;
            self->update_actions();
            const auto outcome = result.value("status").toString();
            if (outcome == "cancelled")
                return;
            if (outcome != "accepted") {
                self->model.service.notify(message("The window changed or access was denied. Select it again."));
                return;
            }
            if (result.value("action") == "close")
                self->model.service.notify(
                    result.value("window_still_visible").toBool()
                        ? message("Close requested. The window is still visible.")
                        : message("Close requested. The window is no longer listed. The app may still be running."));
            if (result.value("action") == "terminate")
                self->model.service.notify(result.value("process_still_running").toBool(true)
                                               ? message("Termination requested. Exit could not be verified.")
                                               : message("The selected process exited."));
        };
        if (!model.owner.request_action(id, action, this, allowed, complete))
            model.service.notify(message("The window changed or access was denied. Select it again."));
        update_actions();
    }

    void render() {
        if (!model.viewing)
            return;
        if (!model.cpu && model.memory)
            sort_cpu = false;
        else if (!model.memory)
            sort_cpu = true;
        cpu->setVisible(model.cpu);
        memory->setVisible(model.memory);
        table->setColumnHidden(1, !model.cpu);
        table->setColumnHidden(2, !model.memory);
        const auto &history = model.buffer.frames();
        const auto size = static_cast<int>(history.size());
        const frame *sample = &model.buffer.current();
        int position = size;
        if (selected_time && size) {
            auto chosen = std::ranges::lower_bound(history, selected_time, {}, &frame::timestamp_ms);
            if (chosen == history.cend())
                --chosen;
            selected_time = chosen->timestamp_ms;
            sample = &*chosen;
            position = static_cast<int>(chosen - history.cbegin());
        } else {
            selected_time = 0;
        }
        {
            const QSignalBlocker block(timeline);
            timeline->setRange(0, size);
            timeline->setValue(position);
        }
        for (auto *button : {live, peak, launch})
            button->setVisible(model.buffer.retention() > 0);
        timeline->setVisible(model.buffer.retention() > 0);
        live->setEnabled(selected_time != 0);
        peak->setEnabled(std::ranges::any_of(history, [this](const auto &entry) {
            return entry.available && (sort_cpu ? entry.cpu_percent >= 0 : entry.memory_bytes >= 0);
        }));
        launch->setEnabled(std::ranges::any_of(history, [](const auto &entry) { return !entry.launches.isEmpty(); }));
        retention->setCurrentIndex(retention->findData(model.buffer.retention()));
        cpu->setChecked(sort_cpu);
        memory->setChecked(!sort_cpu);
        const auto known = selected_time ? sample->available : model.fresh();
        const auto inspect_windows = !selected_time && known && model.windows_ready;
        const bool has_running = std::ranges::any_of(model.service.model.applications(), &app_record::running);
        const bool show_library = has_running && !all_processes && !selected_time;
        library->setEnabled(has_running && !selected_time);
        library->setChecked(show_library);
        processes->setChecked(!show_library);
        applications->setVisible(show_library);
        application_actions->setVisible(show_library);
        table->setVisible(!show_library);
        for (auto *button : {activate, close_window, terminate})
            button->setVisible(!show_library);
        filter->setPlaceholderText(show_library ? message("Find a running app or tag")
                                                : message("Find an app, process or window"));
        filter->setAccessibleName(filter->placeholderText());
        show_applications(show_library);
        charts->set_system(model.buffer, selected_time, model.fresh(), model.cpu, model.memory);
        QStringList details;
        if (!known)
            details << message("Waiting for a system sample…");
        if (sample->timestamp_ms) {
            const auto time = QDateTime::fromMSecsSinceEpoch(sample->timestamp_ms).time().toString("HH:mm:ss");
            details << (selected_time ? message("%1 · History (read only)").arg(time) : message("%1 · Live").arg(time));
            if (sample->gap)
                details << message("Sampling gap");
            if (sample->launches.contains("workspace"))
                details << message("Workspace started");
            if (sample->launches.contains("scenario"))
                details << message("Scenario started");
            if (sample->launches.contains("application"))
                details << message("App launch requested");
        }
        if (!selected_time && known && !show_library)
            details << (model.windows.isEmpty() ? message("No controllable windows on this desktop")
                                                : message("Expand an app to select a window"));
        when->setText(details.join(QStringLiteral("  ·  ")));

        if (show_library) {
            table->clear();
            render_applications();
            count->setText(QString::number(applications->topLevelItemCount()));
            return;
        }
        const auto previous = table->currentItem() ? table->currentItem()->data(0, Qt::UserRole).toString() : QString{};
        QSet<QString> expanded;
        for (int i = 0; i < table->topLevelItemCount(); ++i)
            if (table->topLevelItem(i)->isExpanded())
                expanded.insert(table->topLevelItem(i)->data(0, Qt::UserRole).toString());
        const auto scroll = table->verticalScrollBar()->value();
        const QSignalBlocker block(table);
        table->setUpdatesEnabled(false);
        table->clear();
        struct row {
            const application_load *app;
            app_visual visual;
            QVector<const monitored_window *> windows;
            bool hung;
        };
        QVector<row> rows;
        const auto search = filter->text().trimmed();
        if (known) {
            const auto fallback = appearance::icon("app");
            const auto self = qHash(normalized_path(QCoreApplication::applicationFilePath()));
            for (const auto &app : sample->apps) {
                const auto key = app.executable_hash;
                app_visual visual;
                if (const auto *record = model.service.model.find(catalog.value(key)))
                    visual = {display_name(record->name), model.service.model.application_icon(*record)};
                else if (key == self)
                    visual = {QGuiApplication::applicationDisplayName(), QGuiApplication::windowIcon()};
                else if (const auto *cached = visuals.object(key))
                    visual = *cached;
                if (visual.name.isEmpty())
                    visual.name = display_name(app.name);
                if (visual.icon.isNull())
                    visual.icon = fallback;
                auto app_windows = inspect_windows ? model.for_app(app) : QVector<const monitored_window *>{};
                if (!visual.name.contains(search, Qt::CaseInsensitive) &&
                    !app.name.contains(search, Qt::CaseInsensitive) &&
                    std::ranges::none_of(app_windows, [&](const auto *w) {
                        return w->window.title.contains(search, Qt::CaseInsensitive);
                    }))
                    continue;
                const auto hung = std::ranges::any_of(
                    app_windows, [](const auto *w) { return w->window.unresponsive.value_or(false); });
                rows.append({&app, std::move(visual), std::move(app_windows), hung});
            }
        }
        std::ranges::stable_sort(rows, [this](const auto &a, const auto &b) {
            return a.hung != b.hung ? a.hung : higher(*a.app, *b.app, sort_cpu);
        });
        QTreeWidgetItem *selected = nullptr;
        for (const auto &group : std::as_const(rows)) {
            const auto &app = *group.app;
            const auto &member = app.members.first();
            const auto key = QStringLiteral("app:%1:%2").arg(member.pid).arg(member.start_time);
            auto text = group.visual.name;
            if (app.members.size() > 1)
                text += QStringLiteral(" (%1)").arg(app.members.size());
            if (group.hung)
                text = message("%1 · Not responding").arg(text);
            auto *item = new QTreeWidgetItem(table, {text, cpu_text(app.cpu_percent), memory_text(app.memory_bytes)});
            item->setIcon(0, group.visual.icon);
            item->setToolTip(0, (group.visual.name + " · " + app.name).toHtmlEscaped());
            item->setData(0, Qt::UserRole, key);
            for (int i = 1; i <= 2; ++i)
                item->setTextAlignment(i, Qt::AlignRight | Qt::AlignVCenter);
            if (previous == key)
                selected = item;
            for (const auto *window : group.windows) {
                const auto title = window->window.unresponsive.value_or(false)
                                       ? message("%1 · Not responding").arg(window->window.title)
                                       : window->window.title;
                auto *child = new QTreeWidgetItem(item, {title});
                child->setToolTip(0, (title + " · " + message("PID %1").arg(window->window.pid)).toHtmlEscaped());
                child->setData(0, Qt::UserRole, window->id);
                if (previous == window->id)
                    selected = child;
            }
            item->setExpanded(expanded.contains(key) || !search.isEmpty() || group.hung ||
                              (selected && selected->parent() == item));
        }
        if (selected)
            table->setCurrentItem(selected);
        table->verticalScrollBar()->setValue(scroll);
        table->setUpdatesEnabled(true);
        count->setText(QString::number(table->topLevelItemCount()));
        update_actions();
        load_visuals();
    }

public:
    Panel(State &state, QWidget *parent, const ui_context *context) : QWidget(parent), model(state) {
        setObjectName("system_monitor");
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(8);
        auto *header = new ui_helpers::AdaptiveToolbar;
        header->addWidget(ui_helpers::label(message("Running"), "heading"));
        header->addWidget(count, 1);
        retention->setObjectName("monitor_history");
        retention->setAccessibleName(message("History in memory"));
        retention->setToolTip(retention->accessibleName());
        retention->addItem(message("History off"), 0);
        for (int minutes : {5, 15, 60})
            retention->addItem(message("History · %1 min").arg(minutes), minutes);
        header->addWidget(retention);
        observations->setObjectName("monitor_observations");
        observations->setCheckable(true);
        header->addWidget(observations);
        layout->addLayout(header);
        auto *pages = new QStackedWidget;
        auto *readings = new QWidget;
        pages->addWidget(readings);
        pages->addWidget(new Observations(model));
        layout->addWidget(pages, 1);
        layout = new QVBoxLayout(readings);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(8);
        layout->addWidget(charts);
        connect(observations, &QPushButton::toggled, this, [this, pages](bool show) {
            model.viewing = isVisible() && !show;
            if (show)
                clear_readings();
            retention->setVisible(!show);
            count->setVisible(!show);
            observations->setText(show ? message("Back to live readings") : message("Observed starts"));
            pages->setCurrentIndex(show ? 1 : 0);
            model.update_timer();
            if (!show) {
                index_catalog();
                render();
                filter->setFocus();
            }
        });
        layout->addWidget(when);
        auto *playback = new ui_helpers::AdaptiveToolbar;
        timeline->setAccessibleName(message("Time of sample"));
        timeline->setMinimumWidth(120);
        playback->addWidget(timeline, 1);
        playback->addWidget(peak);
        playback->addWidget(launch);
        playback->addWidget(live);
        layout->addLayout(playback);

        auto *search = new ui_helpers::AdaptiveToolbar;
        library->setObjectName("monitor_library");
        processes->setObjectName("monitor_processes");
        search->addWidget(library);
        search->addWidget(processes);
        connect(library, &QPushButton::clicked, this, [this] {
            all_processes = false;
            render();
        });
        connect(processes, &QPushButton::clicked, this, [this] {
            all_processes = true;
            render();
        });
        filter->setObjectName("monitor_filter");
        filter->setClearButtonEnabled(true);
        search->addWidget(filter, 1);
        for (auto *sort : {cpu, memory}) {
            sort->setCheckable(true);
            search->addWidget(sort);
        }
        layout->addLayout(search);
        running.set_section("running");
        running.setSourceModel(&state.service.model);
        applications->setObjectName("monitor_applications");
        applications->setAccessibleName(library->text());
        applications->setHeaderLabels({message("Application"), QCoreApplication::translate("Fora.Deck", "Tags"),
                                       message("CPU"), message("Memory")});
        setup_application_rows(*applications, &state.service);
        applications->setMinimumHeight(132);
        applications->header()->setStretchLastSection(false);
        applications->header()->setSectionResizeMode(QHeaderView::Fixed);
        applications->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
        for (const int column : {2, 3})
            applications->headerItem()->setTextAlignment(column, Qt::AlignRight | Qt::AlignVCenter);
        applications->header()->setSectionsClickable(true);
        connect(applications->header(), &QHeaderView::sectionClicked, this, [this](int column) {
            if (column == 2 || column == 3) {
                sort_cpu = column == 2;
                render();
            }
        });
        connect(applications, &QTreeWidget::itemSelectionChanged, this, [this] { select_application(); });
        if (context) {
            auto *tools = new ui_helpers::AdaptiveToolbar;
            tools->setContentsMargins(0, 0, 0, 0);
            application_actions->setLayout(tools);
            auto *switch_to = ui_helpers::action_button(context->actions.value("launch"));
            switch_to->setProperty("primary", true);
            tools->addWidget(switch_to);
            tools->addWidget(ui_helpers::action_button(context->actions.value("details")));
            tools->addWidget(ui_helpers::action_button(context->actions.value("terminate"), true));
            connect(applications, &QTreeWidget::itemDoubleClicked, this, [this, context](QTreeWidgetItem *item) {
                if (model.showing_applications && item == applications->currentItem())
                    context->actions.value("launch")->trigger();
            });
            applications->setContextMenuPolicy(Qt::CustomContextMenu);
            connect(applications, &QWidget::customContextMenuRequested, this, [this, context](const QPoint &point) {
                auto *item = applications->itemAt(point);
                if (!item || !model.showing_applications)
                    return;
                applications->setCurrentItem(item);
                std::unique_ptr<QWidget> popup(context->registry->create("application_menu", *context, applications));
                if (auto *menu = qobject_cast<QMenu *>(popup.get()))
                    menu->exec(applications->viewport()->mapToGlobal(point));
            });
        }
        layout->addWidget(applications, 1);
        table->setObjectName("monitor_table");
        table->setProperty("workspace_table", true);
        table->setColumnCount(3);
        table->setHeaderLabels({message("Application"), message("CPU"), message("Memory")});
        table->setMinimumHeight(132);
        table->header()->setStretchLastSection(false);
        table->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        table->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        table->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
        table->setUniformRowHeights(true);
        table->setSelectionMode(QAbstractItemView::SingleSelection);
        layout->addWidget(table, 1);
        layout->addWidget(
            ui_helpers::label(message("— means unavailable. Shared memory may be counted more than once."), "muted"));
        layout->addWidget(application_actions);
        ui_helpers::settings_actions(layout, {activate, close_window, terminate});
        const auto scale_icons = [this] {
            const auto size = appearance::scaled(model.service.settings, 22);
            table->setIconSize(QSize(size, size));
        };
        scale_icons();
        connect(&model.service, &DesktopService::appearance_changed, this, scale_icons);
        connect(&model.owner, &SystemMonitor::updated, this, [this] {
            if (!model.buffer.current().timestamp_ms)
                visuals.clear();
            render();
        });
        connect(&model.service, &DesktopService::catalog_changed, this, [this] {
            if (model.viewing) {
                index_catalog();
                render();
            }
        });
        connect(&model.service.model, &LibraryModel::dataChanged, this,
                [this](const QModelIndex &, const QModelIndex &, const QList<int> &roles) {
                    if (!all_processes && !selected_time &&
                        (roles.isEmpty() || roles.contains(LibraryModel::running_role)))
                        render();
                });
        icon_update.setSingleShot(true);
        icon_update.setInterval(80);
        connect(&model.service.model, &LibraryModel::icon_ready, this, [this] {
            if (model.showing_applications)
                applications->viewport()->update();
            else if (model.viewing && !icon_update.isActive())
                icon_update.start();
        });
        connect(&icon_update, &QTimer::timeout, this, [this] { render(); });
        connect(&lookup, &QFutureWatcher<QVector<executable_info>>::finished, this, [this] {
            if (!model.viewing || lookup_generation != model.generation)
                return;
            for (const auto &info : lookup.result()) {
                QIcon icon;
#ifdef Q_OS_WIN
                if (!info.icon.isNull())
                    icon = QIcon(QPixmap::fromImage(info.icon));
#else
                icon = QFileInfo(info.theme_icon).isAbsolute() ? QIcon(info.theme_icon) : QIcon::fromTheme(info.theme_icon);
#endif
                visuals.insert(info.key, new app_visual{info.name, icon});
            }
            render();
        });
        connect(retention, &QComboBox::activated, this, [this](int index) {
            if (!model.owner.set_history_minutes(retention->itemData(index).toInt())) {
                model.service.notify(message("Could not save the selected history duration."));
                render();
            }
        });
        connect(timeline, &QSlider::valueChanged, this, [this](int value) {
            const auto &frames = model.buffer.frames();
            select_time(value >= 0 && size_t(value) < frames.size() ? frames[value].timestamp_ms : 0);
        });
        connect(live, &QPushButton::clicked, this, [this] { select_time(0); });
        connect(peak, &QPushButton::clicked, this, [this] {
            const frame *best = nullptr;
            for (const auto &entry : model.buffer.frames()) {
                if (entry.available &&
                    (sort_cpu ? entry.cpu_percent >= 0 && (!best || entry.cpu_percent >= best->cpu_percent)
                              : entry.memory_bytes >= 0 && (!best || entry.memory_bytes >= best->memory_bytes)))
                    best = &entry;
            }
            if (best)
                select_time(best->timestamp_ms);
        });
        connect(launch, &QPushButton::clicked, this, [this] {
            const auto &frames = model.buffer.frames();
            for (auto it = frames.crbegin(); it != frames.crend(); ++it) {
                if (!it->launches.isEmpty()) {
                    select_time(it->timestamp_ms);
                    break;
                }
            }
        });
        connect(cpu, &QPushButton::clicked, this, [this] {
            sort_cpu = true;
            render();
        });
        connect(memory, &QPushButton::clicked, this, [this] {
            sort_cpu = false;
            render();
        });
        connect(filter, &QLineEdit::textChanged, this, [this] { render(); });
        connect(table, &QTreeWidget::itemSelectionChanged, this, [this] { update_actions(); });
        connect(table, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem *item) {
            if (item->parent())
                perform("activate");
        });
        connect(activate, &QPushButton::clicked, this, [this] { perform("activate"); });
        connect(close_window, &QPushButton::clicked, this, [this] { perform("close"); });
        connect(terminate, &QPushButton::clicked, this, [this] { perform("terminate"); });
    }
};

QLineEdit *SystemMonitor::visible_filter() const {
    if (!state->panel || !state->panel->isVisible())
        return nullptr;
    auto *filter =
        state->panel->findChild<QLineEdit *>(state->showing_history ? "observation_filter" : "monitor_filter");
    return filter && filter->isVisible() ? filter : nullptr;
}

bool SystemMonitor::showing_applications() const {
    return state->showing_applications;
}

QWidget *SystemMonitor::create_page(QWidget *parent, const ui_context *context) {
    if (state->panel)
        return state->panel;
    auto *contents = new State::Panel(*state, parent, context);
    auto *page = ui_helpers::scroll(contents);
    page->setParent(parent);
    page->setFocusPolicy(Qt::NoFocus);
    connect(qApp, &QApplication::focusChanged, page, [page, contents](QWidget *, QWidget *current) {
        if (current && current->isVisible() && contents->isAncestorOf(current))
            page->ensureWidgetVisible(current, 4, 4);
    });
    state->panel = page;
    connect(page, &QObject::destroyed, this, [this] {
        state->panel.clear();
        state->viewing = false;
        state->showing_applications = false;
        state->update_timer();
    });
    if (auto *presentation = state->service.findChild<PluginPresentation *>())
        presentation->apply_palette(page);
    return page;
}
