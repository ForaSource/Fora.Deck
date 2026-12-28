#include <algorithm>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QtConcurrent/QtConcurrentRun>

#include "Application.h"
#include "WorkspaceCoordinator.h"

namespace {
QString resource_issue(const workspace_item &item) {
    if (const auto issue = foradeck::workspace_item_issue(item); !issue.isEmpty())
        return issue;
    if (item.kind != workspace_item_kind::file && item.kind != workspace_item_kind::folder)
        return {};
    const QFileInfo info(item.target);
    if (!(item.kind == workspace_item_kind::file ? info.isFile() : info.isDir()))
        return QCoreApplication::translate("Workspaces", "File or folder is missing.");
    if (!info.isReadable()
#ifdef Q_OS_UNIX
        || (item.kind == workspace_item_kind::folder && !info.isExecutable())
#endif
    )
        return QCoreApplication::translate("Workspaces", "Permission to open the resource is unavailable.");
    if (item.kind == workspace_item_kind::file) {
        const auto suffix = info.suffix().toCaseFolded();
        static const QStringList launchers{"exe",       "com", "bat", "cmd", "lnk", "url", "desktop",
                                           "msi",       "msp", "ps1", "scr", "pif", "cpl", "hta",
                                           "appref-ms", "vbs", "js",  "jse", "wsf", "sh"};
        if (launchers.contains(suffix) ||
            launchers.contains(QFileInfo(info.canonicalFilePath()).suffix().toCaseFolded())
#ifdef Q_OS_UNIX
            || info.isExecutable()
#endif
        )
            return QCoreApplication::translate("Workspaces", "Add executable targets from the application library.");
    }
    return {};
}

QVector<workspace_window> browser_windows(const workspace_desktop &desktop, const QString &family) {
    QVector<workspace_window> result;
    if (desktop.can_capture)
        for (const auto &window : desktop.windows)
            if (window.handle && window.pid > 0 && window.process_birth && workspace_browser_family(window) == family)
                result.append(window);
    return result;
}

// Native enumeration order changes with focus. Every old window must still be identifiable.
bool subtract_windows(QVector<workspace_window> &windows, const QVector<workspace_window> &previous) {
    for (const auto &old : previous) {
        const auto match =
            std::ranges::find_if(windows, [&](const auto &now) { return same_workspace_window(now, old); });
        if (match == windows.end())
            return false;
        windows.erase(match);
    }
    return true;
}

bool near_frame(const QRect &actual, const QRect &expected) {
    constexpr int tolerance = 24;
    return actual.isValid() && qAbs(actual.x() - expected.x()) <= tolerance &&
           qAbs(actual.y() - expected.y()) <= tolerance && qAbs(actual.width() - expected.width()) <= tolerance &&
           qAbs(actual.height() - expected.height()) <= tolerance;
}

bool distinguishable(const workspace_window &candidate, const QVector<workspace_window> &windows) {
    return std::ranges::count_if(windows, [&](const auto &other) {
               return candidate.title.simplified() == other.title.simplified() && candidate.frame == other.frame &&
                      candidate.pid == other.pid;
           }) == 1;
}

enum class window_selection { unique, explicit_choice, launched };

window_selection selection_for(const bool reuse, const qsizetype candidates, const bool forwarded = false) {
    // A forwarded browser window was paired with its tabs or confirmed by the user.
    if (forwarded || (reuse && candidates > 1))
        return window_selection::explicit_choice;
    return reuse ? window_selection::unique : window_selection::launched;
}

bool still_selected(const workspace_desktop &desktop, const workspace_window &expected, const QString &executable,
                    const window_selection selection) {
    auto matches = workspace_matching_windows(desktop, executable);
    if (selection == window_selection::launched)
        matches.removeIf([&](const auto &candidate) { return candidate.pid != expected.pid; });
    if (selection != window_selection::explicit_choice && matches.size() != 1)
        return false;
    return std::ranges::any_of(matches, [&](const auto &now) { return unchanged_workspace_window(expected, now); });
}

bool rescaled_on_move(const workspace_window &before, const workspace_window &after, const QRect &requested) {
    if (!before.dpi || !after.dpi || before.dpi == after.dpi || after.maximized || before.title != after.title ||
        after.frame.topLeft() != requested.topLeft())
        return false;
    const auto scaled = [&](const int size, const int actual) {
        return qAbs(qint64(size) * after.dpi - qint64(actual) * before.dpi) <= before.dpi;
    };
    return scaled(requested.width(), after.frame.width()) && scaled(requested.height(), after.frame.height());
}
}

WorkspaceCoordinator::WorkspaceCoordinator(std::unique_ptr<WorkspaceWindowBackend> backend, app_launcher launch_app,
                                           resource_launcher open_resource, const int timeout_ms, QObject *parent,
                                           const int tab_timeout_ms)
    : QObject(parent), backend(std::move(backend)), launch_app(std::move(launch_app)),
      open_resource(std::move(open_resource)), timeout_ms(timeout_ms), tab_timeout_ms(tab_timeout_ms) {
    executor.setMaxThreadCount(1);
    launch_timer.setSingleShot(true);
    connect(&launch_timer, &QTimer::timeout, this, [this] {
        if (request_token)
            request_token->store(0);
        launch_request = 0;
        complete_step(workspace_step_state::failed,
                      QCoreApplication::translate("Workspaces", "The launch request did not respond in time."));
    });
}

WorkspaceCoordinator::~WorkspaceCoordinator() {
    if (run_token)
        run_token->store(0);
    if (request_token)
        request_token->store(0);
    executor.clear();
    executor.waitForDone();
}

template <typename Work, typename Finish> void WorkspaceCoordinator::background(Work work, Finish finish) {
    using Result = std::invoke_result_t<Work>;
    auto *watcher = new QFutureWatcher<Result>(this);
    connect(watcher, &QFutureWatcher<Result>::finished, this, [watcher, finish = std::move(finish)] {
        watcher->deleteLater();
        finish(watcher->result());
    });
    watcher->setFuture(QtConcurrent::run(&executor, std::move(work)));
}

void WorkspaceCoordinator::set_capabilities(workspace_desktop desktop) {
    desktop.windows.clear();
    capabilities = std::move(desktop);
    emit capabilities_changed();
}

void WorkspaceCoordinator::check_capabilities() {
    if (probing)
        return;
    probing = true;
    background([backend = backend] { return backend->snapshot(); },
               [this](workspace_desktop desktop) {
                   probing = false;
                   set_capabilities(std::move(desktop));
               });
}

quint64 WorkspaceCoordinator::capture(QVector<app_record> applications) {
    if (active() || capturing())
        return 0;
    const auto id = capture_id = ++next_capture;
    background(
        [backend = backend, applications = std::move(applications)] {
            auto desktop = backend->snapshot();
            return std::pair{desktop, workspace_capture(desktop, applications)};
        },
        [this, id](const auto &result) {
            capture_id = 0;
            set_capabilities(result.first);
            emit capture_ready(id, result.second);
        });
    return id;
}

QString workspace_launch_profile(const workspace_item &item, const app_record &app) {
    // An empty browser set profile selects the browser default, regardless of the library card's mode.
    if (item.browser_set || !item.launch_profile.isEmpty())
        return item.launch_profile;
    return app.default_launch_profile.isEmpty() ? QStringLiteral("configured") : app.default_launch_profile;
}

WorkspaceCoordinator::Entry WorkspaceCoordinator::preflight(workspace_item item,
                                                            const QVector<app_record> &applications) {
    Entry entry;
    entry.item = std::move(item);
    if (!entry.item.enabled)
        return entry;
    entry.issue = resource_issue(entry.item);
    if (!entry.issue.isEmpty() || entry.item.kind != workspace_item_kind::application)
        return entry;
    const auto found = std::ranges::find(applications, entry.item.application_id, &app_record::id);
    if (found == applications.cend()) {
        entry.issue = QCoreApplication::translate("Workspaces", "Library application is missing.");
        return entry;
    }
    try {
        const auto profile = workspace_launch_profile(entry.item, *found);
        if (entry.item.browser_set)
            Application::with_workspace_browser_set(*found, profile, *entry.item.browser_set);
        else
            Application::with_launch_profile(*found, profile);
        if (!Application::target_available(*found))
            entry.issue = QCoreApplication::translate("Workspaces", "Application target is unavailable.");
        else if (!found->working_directory.isEmpty() && !QFileInfo(found->working_directory).isDir())
            entry.issue = QCoreApplication::translate("Workspaces", "Application working directory is unavailable.");
#ifdef Q_OS_UNIX
        else if (Application::target_kind(*found) == "executable" && !QFileInfo(found->path).isExecutable())
            entry.issue = QCoreApplication::translate("Workspaces", "Application lacks permission to execute.");
#endif
        if (entry.issue.isEmpty() && Application::target_kind(*found) == "desktop")
            Application::resolve_application(found->path);
        if (entry.issue.isEmpty() && Application::file_target(*found)) {
            const auto issue = Application::new_instance_error(*found);
            entry.allow_fresh = issue.isEmpty();
            if (!entry.item.reuse_existing)
                entry.issue = issue;
        }
        entry.app = *found;
#ifdef Q_OS_LINUX
        if (entry.issue.isEmpty() && QFileInfo(found->path).suffix() == "desktop")
            entry.app->approved_desktop_digest = Application::desktop_digest(found->path);
#endif
        // A browser launched as a catalog application can also forward its command to an existing
        // process. A recorded readiness check still requires its own verified target window.
        if (!entry.item.condition)
            entry.browser_family = Application::browser_family(*found);
        entry.executable = workspace_executable(*found);
        if (entry.item.condition && !entry.item.condition->manual &&
            workspace_application_key(entry.executable) != entry.item.condition->application_key)
            entry.issue = QCoreApplication::translate(
                "Automation", "The client changed. Record its actions again before running this workspace.");
        entry.can_reuse = workspace_can_reuse(*found, profile);
    } catch (const std::exception &error) {
        entry.issue = QString::fromUtf8(error.what());
    }
    return entry;
}

QJsonObject WorkspaceCoordinator::check_resources(const workspace_record &workspace,
                                                  const QVector<app_record> &applications,
                                                  const workspace_desktop &desktop) {
    QJsonArray rows;
    bool can_run = false;
    bool source_available = false;
    for (const auto &item : workspace.items) {
        const auto entry = preflight(item, applications);
        const auto blocked = item.requires_ready && !source_available;
        const auto available = item.enabled && entry.issue.isEmpty() && !blocked;
        if (item.condition)
            source_available = available;
        can_run |= available;
        QJsonObject row{{"itemId", QString::number(item.id)},
                        {"status", !item.enabled ? "disabled"
                                   : blocked     ? "blocked"
                                   : available   ? "available"
                                                 : "unavailable"}};
        if (item.placement)
            row.insert("placementSupported", desktop.can_place);
        if (item.condition)
            row.insert("readinessRequired", true);
        rows.append(row);
    }
    return {{"canRun", can_run}, {"items", rows}};
}

quint64 WorkspaceCoordinator::prepare(workspace_record workspace, QVector<app_record> applications,
                                      const qint64 retry_item_id) {
    if (active() || capturing() || !foradeck::workspace_record_issue(workspace).isEmpty())
        return 0;
    if (retry_item_id && !can_retry(workspace, retry_item_id))
        return 0;
    source_workspace = workspace;
    if (retry_item_id)
        workspace.items.removeIf([=](const auto &item) { return item.id != retry_item_id; });
    const auto id = ++generation;
    if (run_token)
        run_token->store(0);
    run_token = std::make_shared<std::atomic<quint64>>(id);
    run_clock.start();
    readiness.reset();
    automation.reset();
    if (std::ranges::any_of(workspace.items, [](const auto &item) { return item.condition.has_value(); }))
        automation = workspace;
    late_checks.clear();
    total_duration = 0;
    final_outcome = workspace_outcome::none;
    phase = Phase::preflight;
    steps.clear();
    entries.clear();
    index = 0;
    for (const auto &item : workspace.items) {
        workspace_step_report step;
        step.item_id = item.id;
        step.label = workspace_item_label(item, applications);
        step.requires_ready = item.requires_ready;
        step.condition_source = item.condition.has_value();
        step.condition_manual = item.condition && (item.condition->manual || !probe_condition);
        step.requested_tabs = item.browser_set ? item.browser_set->urls.size() : 0;
        step.state = item.enabled ? workspace_step_state::pending : workspace_step_state::disabled;
        step.placement_requested = item.enabled && item.placement.has_value();
        steps.append(std::move(step));
    }
    emit changed();
    if (id != generation || phase != Phase::preflight)
        return 0;
    background(
        [backend = backend, token = run_token, id, items = std::move(workspace.items),
         applications = std::move(applications)] {
            auto desktop = backend->snapshot();
            QVector<Entry> entries;
            QHash<QString, int> configurations;
            for (const auto &item : items) {
                if (token->load() != id)
                    return std::pair{std::move(desktop), QVector<Entry>{}};
                auto entry = preflight(item, applications);
                if (entry.app && entry.issue.isEmpty() &&
                    (item.browser_set || (item.reuse_existing && entry.can_reuse)))
                    entry.candidates = workspace_matching_windows(desktop, entry.executable);
                if (desktop.can_capture && item.reuse_existing && entry.can_reuse && !entry.executable.isEmpty())
                    configurations.insert(entry.executable, 0);
                entries.append(std::move(entry));
            }
            if (!configurations.isEmpty()) {
                for (const auto &app : applications) {
                    if (token->load() != id)
                        return std::pair{std::move(desktop), QVector<Entry>{}};
                    auto found = configurations.find(workspace_executable(app));
                    if (found != configurations.end())
                        ++*found;
                }
                for (auto &entry : entries)
                    entry.ambiguous_configuration = configurations.value(entry.executable) > 1;
            }
            return std::pair{std::move(desktop), std::move(entries)};
        },
        [this, id](const auto &result) {
            if (id != generation || phase != Phase::preflight)
                return;
            entries = result.second;
            set_capabilities(result.first);
            if (id != generation || phase != Phase::preflight)
                return;
            // Report known failures even if an earlier resource is still waiting for its window.
            for (qsizetype i = 0; i < entries.size(); ++i) {
                if (!entries[i].issue.isEmpty()) {
                    steps[i].state = workspace_step_state::skipped;
                    steps[i].detail = entries[i].issue;
                }
            }
            phase = Phase::confirm;
            emit changed();
            if (id == generation && awaiting_confirmation())
                emit preflight_ready(id);
        });
    return id;
}

bool WorkspaceCoordinator::start(const quint64 id) {
    if (id != generation || phase != Phase::confirm)
        return false;
    phase = Phase::running;
    emit started(id);
    if (generation != id || phase != Phase::running)
        return false;
    next();
    return true;
}

QVector<workspace_window_choice> WorkspaceCoordinator::window_choices() const {
    QVector<workspace_window_choice> choices;
    if (!awaiting_confirmation())
        return choices;
    for (qsizetype i = 0; i < entries.size(); ++i) {
        const auto &entry = entries[i];
        if (!entry.needs_choice())
            continue;
        workspace_window_choice choice{
            i, {}, entry.allow_fresh && !entry.item.condition, entry.item.browser_set.has_value()};
        if (!choice.browser && !entry.ambiguous_configuration) {
            for (const auto &candidate : entry.candidates) {
                if (!distinguishable(candidate, entry.candidates)) {
                    choice.windows.append(QString{});
                    continue;
                }
                const auto title = candidate.title.isEmpty()
                                       ? QCoreApplication::translate("Workspaces", "Untitled window")
                                       : candidate.title;
                auto description = title;
                if (const auto layout = workspace_capture_placement(candidate, capabilities.monitors)) {
                    if (capabilities.monitors.size() > 1)
                        description += " · " + workspace_monitor_label(layout->monitor_id, capabilities.monitors);
                    if (std::ranges::count_if(entry.candidates, [&](const auto &other) {
                            return candidate.title.simplified() == other.title.simplified();
                        }) > 1) {
                        const auto x = layout->geometry.center().x();
                        description += " · " + (x < 0.4   ? QCoreApplication::translate("Workspaces", "On the left")
                                                : x > 0.6 ? QCoreApplication::translate("Workspaces", "On the right")
                                                          : QCoreApplication::translate("Workspaces", "In the center"));
                    }
                }
                choice.windows.append(description);
            }
            // Never make users guess between two identical labels.
            const auto labels = choice.windows;
            for (auto &label : choice.windows)
                if (labels.count(label) != 1)
                    label.clear();
        }
        choices.append(std::move(choice));
    }
    return choices;
}

bool WorkspaceCoordinator::choose_windows_automatically(const quint64 id) {
    if (generation != id || !awaiting_confirmation())
        return false;
    for (qsizetype step = 0; step < entries.size(); ++step) {
        const auto &entry = entries[step];
        if (!entry.needs_choice())
            continue;
        // Detailed window labels are only needed when a user will actually choose between them.
        const bool unique = entry.candidates.size() == 1 && !entry.ambiguous_configuration;
        const auto choice = entry.item.browser_set ? (entry.allow_fresh ? 1 : 0) : unique ? 2 : 0;
        if (!choose_window(id, step, choice))
            return false;
    }
    return true;
}

bool WorkspaceCoordinator::choose_window(const quint64 id, const qsizetype step, const qsizetype choice) {
    if (generation != id || !awaiting_confirmation() || step < 0 || step >= entries.size())
        return false;
    auto &entry = entries[step];
    if (entry.candidates.isEmpty() || !entry.issue.isEmpty())
        return false;
    if (choice == 0) {
        entry.issue =
            entry.ambiguous_configuration
                ? QCoreApplication::translate("Workspaces", "The existing window matches several launch "
                                                            "configurations. Turn off reuse to request a fresh launch.")
            : entry.candidates.size() > 1
                ? QCoreApplication::translate("Workspaces",
                                              "Several windows match. Turn off reuse to request a fresh launch.")
                : QCoreApplication::translate("Workspaces", "Skipped during preflight.");
        steps[step].state = workspace_step_state::skipped;
        steps[step].detail = entry.issue;
    } else if (choice == 1 && entry.allow_fresh && !entry.item.condition) {
        entry.launch_fresh = true;
    } else if (choice >= 2 && choice - 2 < entry.candidates.size() && !entry.ambiguous_configuration &&
               !entry.item.browser_set && distinguishable(entry.candidates[choice - 2], entry.candidates)) {
        entry.chosen = entry.candidates[choice - 2];
    } else {
        return false;
    }
    return true;
}

bool WorkspaceCoordinator::can_retry(const workspace_record &workspace, const qint64 item_id) const {
    if (active() || capturing() || !item_id || !workspace.id || workspace != source_workspace)
        return false;
    // A dependent action can only be evaluated as part of its original sequence.
    if (std::ranges::any_of(workspace.items, [](const auto &item) { return item.condition || item.requires_ready; }))
        return false;
    const auto item = std::ranges::find(workspace.items, item_id, &workspace_item::id);
    if (item == workspace.items.cend() || !item->enabled)
        return false;
    const auto step = std::ranges::find(steps, item_id, &workspace_step_report::item_id);
    return step != steps.cend() && step - steps.cbegin() < entries.size() &&
           entries[step - steps.cbegin()].item == *item && !step->requested && !step->opened && !step->reused &&
           (step->state == workspace_step_state::failed || step->state == workspace_step_state::skipped ||
            step->state == workspace_step_state::cancelled);
}

#ifdef Q_OS_LINUX
bool WorkspaceCoordinator::matches_desktop_digest(const qint64 app_id, const QByteArray &digest) const {
    return !digest.isEmpty() && std::ranges::all_of(entries, [&](const auto &entry) {
        return !entry.app || entry.app->id != app_id || !entry.issue.isEmpty() ||
               entry.app->approved_desktop_digest == digest;
    });
}
#endif

bool WorkspaceCoordinator::matches_catalog(const catalog_snapshot &catalog) const {
    if (source_workspace.id && std::ranges::find(catalog.workspaces, source_workspace) == catalog.workspaces.cend())
        return false;
    for (const auto &entry : entries) {
        if (!entry.app)
            continue;
        const auto &app = *entry.app;
        const auto found = std::ranges::find(catalog.applications, app.id, &app_record::id);
        if (found == catalog.applications.cend() || found->configuration_id != app.configuration_id ||
            found->path != app.path || found->target_kind != app.target_kind ||
            found->executable_path != app.executable_path || found->arguments != app.arguments ||
            found->working_directory != app.working_directory ||
            found->default_launch_profile != app.default_launch_profile)
            return false;
    }
    return true;
}

workspace_outcome WorkspaceCoordinator::completed_outcome() const {
    const auto accepted = std::ranges::any_of(steps, [](const auto &step) { return step.opened || step.reused; });
    const auto incomplete = std::ranges::any_of(steps, [](const auto &step) {
        return step.state == workspace_step_state::failed || step.state == workspace_step_state::skipped ||
               step.state == workspace_step_state::unverified || step.browser_tabs_unconfirmed ||
               step.activation_failed || (step.placement_requested && !step.placement_verified);
    });
    return !accepted    ? workspace_outcome::failed
           : incomplete ? workspace_outcome::partial
                        : workspace_outcome::completed;
}

void WorkspaceCoordinator::next() {
    while (index < steps.size() && steps[index].state == workspace_step_state::disabled)
        ++index;
    if (index >= steps.size()) {
        phase = Phase::verifying;
        verification_changed();
        return;
    }
    step_clock.start();
    steps[index].started_ms = run_clock.elapsed();
    const auto &entry = entries[index];
    if (entry.item.requires_ready && (!readiness || !readiness->confirmed)) {
        block_dependent();
        return;
    }
    if (!entry.issue.isEmpty()) {
        complete_step(workspace_step_state::skipped, entry.issue);
        return;
    }
    const auto id = generation;
    const auto step = index;
    update_step(workspace_step_state::checking, {});
    if (!current(id, step))
        return;
    if (!entry.app) {
        background(
            [item = entry.item, check = readiness_guard()] {
                auto issue = resource_issue(item);
                return std::pair{issue, !issue.isEmpty() || !check || check()};
            },
            [this, id, step](const auto &result) {
                if (!current(id, step))
                    return;
                const auto &[issue, ready] = result;
                if (!ready) {
                    block_dependent();
                    return;
                }
                if (!issue.isEmpty()) {
                    complete_step(workspace_step_state::skipped, issue);
                    return;
                }
                const auto &item = entries[index].item;
                const auto url = item.kind == workspace_item_kind::url ? QUrl(item.target, QUrl::StrictMode)
                                                                       : QUrl::fromLocalFile(item.target);
                steps[index].requested_ms = run_clock.elapsed();
                steps[index].requested = true;
                const auto opened = open_resource(url);
                if (!current(id, step))
                    return;
                steps[index].requested = opened;
                steps[index].opened = opened;
                if (opened)
                    steps[index].accepted_ms = run_clock.elapsed();
                complete_step(
                    opened ? workspace_step_state::opened : workspace_step_state::failed,
                    opened ? QCoreApplication::translate(
                                 "Workspaces", "The system accepted the request. Opening remains unconfirmed.")
                           : QCoreApplication::translate("Workspaces", "The system did not accept the open request."));
            });
        return;
    }
    background(
        [backend = backend, entry, check = readiness_guard()] {
            auto desktop = backend->snapshot();
            std::optional<BrowserEvidence> snapshot;
            if (entry.item.browser_set && !entry.item.browser_set->private_window && desktop.can_capture) {
                const auto directory = foradeck::workspace_browser_profile(*entry.app, entry.item.launch_profile);
                auto previous = browser_windows(desktop, entry.browser_family);
                auto before = foradeck::begin_browser_tab_check(directory, entry.browser_family, previous.isEmpty());
                if (before)
                    snapshot = BrowserEvidence{std::move(*before), std::move(previous)};
            }
            return std::tuple{std::move(desktop), std::move(snapshot), !check || check()};
        },
        [this, id, step](auto result) {
            if (current(id, step)) {
                if (!std::get<2>(result)) {
                    block_dependent();
                    return;
                }
                browser_evidence = std::move(std::get<1>(result));
                resolve_app(std::move(std::get<0>(result)));
            }
        });
}

void WorkspaceCoordinator::resolve_app(workspace_desktop desktop) {
    const auto &entry = entries[index];
    previous_windows = workspace_matching_windows(desktop, entry.executable);
    const auto should_reuse = entry.item.reuse_existing && entry.can_reuse && !entry.launch_fresh;
    if (should_reuse && entry.ambiguous_configuration && !previous_windows.isEmpty()) {
        complete_step(workspace_step_state::skipped,
                      QCoreApplication::translate("Workspaces",
                                                  "The existing window matches several launch configurations. Turn "
                                                  "off reuse to request a fresh launch."));
        return;
    }
    // A window selected by uniqueness must still be the only match at dispatch.
    if (should_reuse && previous_windows.size() > 1 && (!entry.chosen || entry.candidates.size() == 1)) {
        complete_step(workspace_step_state::skipped,
                      QCoreApplication::translate("Workspaces",
                                                  "Several windows match. Turn off reuse to request a fresh launch."));
        return;
    }
    if (entry.chosen) {
        const auto chosen = std::ranges::find_if(
            previous_windows, [&](const auto &window) { return unchanged_workspace_window(*entry.chosen, window); });
        if (chosen == previous_windows.cend())
            complete_step(workspace_step_state::skipped,
                          QCoreApplication::translate("Workspaces", "The chosen window changed. Review it again."));
        else
            use_window(*chosen, desktop, true);
        return;
    }
    if (should_reuse && previous_windows.size() == 1) {
        if (entry.candidates.size() != 1 ||
            !unchanged_workspace_window(entry.candidates.front(), previous_windows.front()) ||
            (entry.item.condition && entry.item.placement)) {
            complete_step(workspace_step_state::skipped,
                          QCoreApplication::translate("Workspaces", "The chosen window changed. Review it again."));
            return;
        }
        if (entry.item.condition) {
            // Until the control matches, this may be another project. Probing does not require focus.
            target_window = previous_windows.front();
            steps[index].window_ms = run_clock.elapsed();
            steps[index].reused = true;
            complete_step(workspace_step_state::reused, {});
        } else {
            use_window(previous_windows.front(), desktop, true);
        }
        return;
    }
    const auto id = generation;
    const auto step = index;
    set_capabilities(std::move(desktop));
    if (!current(id, step))
        return;
    launched_pid = 0;
    update_step(workspace_step_state::launching, {});
    if (!current(id, step))
        return;
#ifdef Q_OS_LINUX
    if (!entry.app->approved_desktop_digest.isEmpty()) {
        try {
            if (Application::desktop_digest(entry.app->path) != entry.app->approved_desktop_digest) {
                complete_step(workspace_step_state::skipped,
                              QCoreApplication::translate("Workspaces",
                                                          "Application configuration changed. Run preflight again."));
                return;
            }
        } catch (const std::exception &error) {
            complete_step(workspace_step_state::skipped, QString::fromUtf8(error.what()));
            return;
        }
    }
#endif
    request_token = std::make_shared<std::atomic<quint64>>(generation);
    browser_launch_time = QDateTime::currentMSecsSinceEpoch();
    steps[index].requested = true;
    const auto requested_ms = run_clock.elapsed();
    const auto request =
        launch_app(*entry.app, workspace_launch_profile(entry.item, *entry.app),
                   entry.launch_fresh || !entry.item.reuse_existing, generation, request_token, entry.item.browser_set);
    if (!current(id, step))
        return;
    launch_request = request;
    steps[index].requested = launch_request != 0;
    if (launch_request) {
        steps[index].requested_ms = requested_ms;
        launch_timer.start(timeout_ms);
    } else
        complete_step(workspace_step_state::failed,
                      QCoreApplication::translate("Workspaces", "The application is busy."));
}

void WorkspaceCoordinator::launch_finished(const operation_result &result, const qint64 process_id) {
    if (phase != Phase::running || !launch_request || launch_request != result.id ||
        result.state == operation_state::loading)
        return;
    launch_timer.stop();
    launch_request = 0;
    request_token.reset();
    if (result.state != operation_state::completed) {
        steps[index].requested = false;
        complete_step(workspace_step_state::failed,
                      result.error.user_message.isEmpty()
                          ? QCoreApplication::translate("Workspaces", "Could not open the application.")
                          : result.error.user_message);
        return;
    }
    const auto &entry = entries[index];
    launched_pid = process_id;
    steps[index].opened = true;
    steps[index].accepted_ms = run_clock.elapsed();
    if (!entry.browser_family.isEmpty() && !entry.item.placement) {
        complete_step(workspace_step_state::opened,
                      entry.item.browser_set || previous_windows.isEmpty()
                          ? QString{}
                          : QCoreApplication::translate("Workspaces", "The browser may use an existing window."));
    } else if (!entry.browser_family.isEmpty() &&
               (!capabilities.can_capture || !capabilities.can_place || entry.executable.isEmpty() ||
                (!launched_pid && previous_windows.isEmpty()))) {
        complete_step(workspace_step_state::opened,
                      QCoreApplication::translate("Workspaces", "Window placement is unavailable."));
    } else if (!capabilities.can_capture) {
        complete_step(
            workspace_step_state::opened,
            capabilities.limitation.isEmpty()
                ? QCoreApplication::translate("Workspaces", "Launch accepted. Window verification is unavailable.")
                : capabilities.limitation);
    } else if (entry.executable.isEmpty() || (!launched_pid && entry.browser_family.isEmpty())) {
        complete_step(
            workspace_step_state::unverified,
            QCoreApplication::translate("Workspaces", "Launch accepted. Window identity could not be verified."));
    } else {
        update_step(workspace_step_state::waiting, {});
        readiness_started = step_clock.elapsed();
        wait_for_window();
    }
}

void WorkspaceCoordinator::wait_for_window() {
    const auto id = generation;
    const auto step = index;
    background(
        [backend = backend] { return backend->snapshot(); },
        [this, id, step](const workspace_desktop &desktop) {
            if (!current(id, step))
                return;
            auto matches = workspace_matching_windows(desktop, entries[index].executable);
            const auto same_count = matches.size() == previous_windows.size();
            matches.removeIf([this](const auto &window) {
                return std::ranges::any_of(previous_windows,
                                           [&](const auto &old) { return same_workspace_window(window, old); });
            });
            // A browser can hand off to an existing process. Remember the candidate now,
            // but defer positioning until the requested tabs have been independently confirmed.
            const auto elapsed = step_clock.elapsed() - readiness_started;
            const auto &family = entries[index].browser_family;
            const bool existing_only = same_count && !previous_windows.isEmpty() && matches.isEmpty();
            const auto known_process = [this](const auto &window) {
                return std::ranges::any_of(previous_windows, [&](const auto &old) {
                    return old.pid == window.pid && old.process_birth == window.process_birth &&
                           old.executable == window.executable;
                });
            };
            // Some launchers report the PID of a process which already owns other windows.
            const auto launched = [&](const auto &window) {
                return launched_pid > 0 && window.pid == launched_pid && !known_process(window);
            };
            const auto handoff = !family.isEmpty() && matches.size() == 1 && known_process(matches.front());
            if (handoff && entries[index].item.placement) {
                auto windows = workspace_matching_windows(desktop, entries[index].executable);
                if (subtract_windows(windows, previous_windows) && windows.size() == 1) {
                    // Keep only the new native window. A locked session cannot authorize an automatic move.
                    entries[index].handoff = windows.front();
                    entries[index].candidates = previous_windows;
                    steps[index].window_ms = run_clock.elapsed();
                }
            }
            if (handoff && browser_evidence) {
                auto windows = browser_windows(desktop, family);
                if (subtract_windows(windows, browser_evidence->previous) && windows.size() == 1 &&
                    same_workspace_window(windows.front(), matches.front())) {
                    browser_evidence->forwarded = windows.front();
                    steps[index].window_ms = run_clock.elapsed();
                }
            }
            matches.removeIf([&](const auto &window) { return !launched(window); });
            // A running browser can open a tab without ever creating another native window.
            // Allow a short interval for a new one, but never move an old window on this evidence.
            constexpr int handoff_grace_ms = 1000;
            const auto &entry = entries[index];
            if (!family.isEmpty() && matches.size() != 1 &&
                (handoff || elapsed >= timeout_ms || (existing_only && elapsed >= handoff_grace_ms))) {
                auto detail =
                    QCoreApplication::translate("Workspaces", "Could not identify the browser window for positioning.");
                if (entry.handoff) {
                    detail = entry.item.browser_set
                                 ? QCoreApplication::translate(
                                       "Workspaces",
                                       "New window found. Review it before moving it if the tabs cannot be verified.")
                                 : QCoreApplication::translate("Workspaces",
                                                               "New browser window found. Review it before moving it.");
                }
                complete_step(workspace_step_state::opened, detail);
                return;
            }
            if (matches.size() == 1) {
                use_window(matches.front(), desktop, false);
            } else if (elapsed >= timeout_ms) {
                complete_step(
                    workspace_step_state::unverified,
                    matches.size() > 1
                        ? QCoreApplication::translate("Workspaces", "Launch accepted. Several new windows match.")
                        : QCoreApplication::translate("Workspaces",
                                                      "Launch accepted. No matching window appeared in time."));
            } else {
                QTimer::singleShot(family.isEmpty() ? 300 : 100, this, [this, id, step] {
                    if (current(id, step))
                        wait_for_window();
                });
            }
        });
}

void WorkspaceCoordinator::use_window(const workspace_window &window, const workspace_desktop &desktop,
                                      const bool reuse) {
    const auto &placement = entries[index].item.placement;
    const auto *monitor =
        placement && desktop.can_place ? workspace_find_monitor(placement->monitor_id, desktop.monitors) : nullptr;
    const auto id = generation;
    const auto step = index;
    target_window = window;
    steps[index].window_ms = run_clock.elapsed();
    target_frame = monitor ? workspace_restore_frame(*placement, monitor->work_area) : QRect{};
    placement_monitor = monitor ? monitor->id : QString{};
    placement_note = placement && monitor && !placement->monitor_id.isEmpty() && monitor->id != placement->monitor_id
                         ? QCoreApplication::translate("Workspaces", "The saved monitor was unavailable.")
                         : QString{};
    if (target_frame.isValid())
        update_step(workspace_step_state::positioning, {});
    if (!current(id, step))
        return;
    const auto selection = selection_for(reuse, entries[index].candidates.size());
    background(
        [backend = backend, token = run_token, id, window, reuse, frame = target_frame, selection,
         executable = entries[index].executable, maximize = placement && placement->maximized] {
            if (reuse && (!still_selected(backend->snapshot(), window, executable, selection) || token->load() != id))
                return std::tuple{false, false, false, false};
            const auto activated = !reuse || backend->activate(window);
            if (!frame.isValid() || token->load() != id)
                return std::tuple{true, activated, false, false};
            // Activation can itself trigger other windows or a layout change.
            const auto current = backend->snapshot();
            const bool attempt =
                current.can_place && still_selected(current, window, executable, selection) && token->load() == id;
            return std::tuple{true, activated, attempt, attempt && backend->place(window, frame, maximize)};
        },
        [this, id, step, reuse, unsupported = desktop.limitation,
         needs_placement = placement.has_value()](const auto &result) {
            if (!current(id, step))
                return;
            const auto [selected, activated, attempted, moved] = result;
            if (!selected) {
                complete_step(workspace_step_state::skipped,
                              QCoreApplication::translate("Workspaces", "The chosen window changed. Review it again."));
                return;
            }
            steps[index].reused = reuse;
            steps[index].activation_failed = !activated;
            steps[index].placement_attempted = attempted;
            if (moved) {
                if (!activated)
                    placement_note += ' ' + QCoreApplication::translate("Workspaces", "Window activation was refused.");
                verify_placement({id, step, target_window, target_frame, placement_monitor, false});
                return;
            }
            QString detail;
            if (!activated)
                detail = QCoreApplication::translate("Workspaces", "The existing window could not be activated.");
            if (needs_placement) {
                const auto issue =
                    target_frame.isValid() && !attempted
                        ? QCoreApplication::translate("Workspaces", "The chosen window changed. Review it again.")
                    : target_frame.isValid()
                        ? QCoreApplication::translate("Workspaces", "Window placement was refused.")
                    : unsupported.isEmpty()
                        ? QCoreApplication::translate("Workspaces", "Window placement is unavailable.")
                        : unsupported;
                detail = detail.isEmpty() ? issue : detail + ' ' + issue;
            }
            complete_step(!activated ? workspace_step_state::unverified
                          : reuse    ? workspace_step_state::reused
                                     : workspace_step_state::ready,
                          detail);
        });
}

void WorkspaceCoordinator::verify_placement(PlacementCheck check) {
    if (check.id != generation || final_outcome == workspace_outcome::cancelled)
        return;
    background(
        [backend = backend] { return backend->snapshot(); },
        [this, check = std::move(check)](const workspace_desktop &desktop) {
            if (check.id != generation || final_outcome == workspace_outcome::cancelled)
                return;
            const auto window = std::ranges::find_if(desktop.windows, [&](const auto &candidate) {
                return same_workspace_window(candidate, check.window) && !candidate.minimized;
            });
            const auto *monitor = workspace_find_monitor(check.monitor, desktop.monitors);
            const auto maximized = entries[check.step].item.placement->maximized;
            const bool verified = window != desktop.windows.cend() && window->maximized == maximized && monitor &&
                                  monitor->id == check.monitor &&
                                  (maximized ? monitor->work_area.contains(window->frame.center())
                                             : near_frame(window->frame, check.frame));
            // SetWindowPlacement can expose the requested frame before the application processes WM_DPICHANGED.
            // A cross-monitor move needs a settled read-back even when the first snapshot already matches.
            if (verified && check.window.dpi && !monitor->work_area.contains(check.window.frame.center()) &&
                check.deadline.remainingTime() > 1500) {
                QTimer::singleShot(100, this, [this, check] { verify_placement(check); });
                return;
            }
            // Some per-monitor-aware clients scale the requested physical size once more on WM_DPICHANGED.
            // Correct only that exact transition, never a user move or an arbitrary size mismatch.
            if (!verified && !check.scale_checked && !maximized && check.deadline.remainingTime() > 1250 &&
                window != desktop.windows.cend() && monitor && monitor->id == check.monitor &&
                rescaled_on_move(check.window, *window, check.frame)) {
                auto retry = check;
                retry.scale_checked = true;
                const auto &entry = entries[check.step];
                const auto selection =
                    selection_for(steps[check.step].reused, entry.candidates.size(), check.forwarded);
                background(
                    [backend = backend, token = run_token, retry, observed = *window, area = monitor->work_area,
                     selection, executable = entry.executable] {
                        const auto latest = backend->snapshot();
                        const auto *screen = workspace_find_monitor(retry.monitor, latest.monitors);
                        if (!latest.can_place || !screen || screen->id != retry.monitor || screen->work_area != area)
                            return false;
                        return still_selected(latest, observed, executable, selection) && token->load() == retry.id &&
                               retry.deadline.remainingTime() > 1250 && backend->place(observed, retry.frame, false);
                    },
                    [this, retry](bool) { verify_placement(retry); });
                return;
            }
            if (!verified && !check.deadline.hasExpired()) {
                QTimer::singleShot(check.forwarded ? 100 : 250, this, [this, check] { verify_placement(check); });
                return;
            }
            auto &step = steps[check.step];
            step.placement_verified = verified;
            if (verified)
                step.placement_ms = run_clock.elapsed();
            const auto detail =
                verified ? QCoreApplication::translate("Workspaces", "Window positioned on %1.")
                               .arg(workspace_monitor_label(check.monitor, desktop.monitors))
                         : QCoreApplication::translate("Workspaces",
                                                       "The window manager did not confirm the requested placement.");
            const auto state = verified      ? workspace_step_state::positioned
                               : step.reused ? workspace_step_state::reused
                                             : workspace_step_state::ready;
            if (check.forwarded) {
                step.state = state;
                step.checking_tabs = false;
                step.checking_placement = false;
                step.detail += ' ' + detail;
                step.duration_ms = run_clock.elapsed() - step.started_ms;
                verification_changed();
            } else {
                complete_step(state, verified ? (detail + ' ' + placement_note).trimmed() : detail);
            }
        });
}

bool WorkspaceCoordinator::current(const quint64 id, const qsizetype step) const {
    return phase == Phase::running && id == generation && step == index;
}

void WorkspaceCoordinator::update_step(const workspace_step_state state, const QString &detail) {
    steps[index].state = state;
    steps[index].detail = detail;
    emit changed();
}

std::shared_ptr<WorkspaceCoordinator::BrowserBatch>
WorkspaceCoordinator::record_browser_launch(BrowserEvidence evidence) {
    // A session snapshot can lag behind several launches. Only group accepted requests with
    // the same profile and identical pre-launch evidence, never just the same executable.
    const auto found =
        std::ranges::find_if(browser_batches, [&](const auto &batch) { return batch->before == evidence.before; });
    auto batch = found == browser_batches.end() ? std::make_shared<BrowserBatch>() : *found;
    if (found == browser_batches.end()) {
        // A lagging baseline can mistake an old window's first flush for the new request.
        // Only a known batch can account for an earlier addition that is still awaiting its flush.
        const auto initial = std::visit([](const auto &before) { return before.windows.size(); }, evidence.before);
        if (initial != evidence.previous.size())
            return {};
        batch->before = std::move(evidence.before);
        batch->previous = evidence.previous;
        browser_batches.append(batch);
    }

    // Only a sequence of single, independently observed additions establishes native identities.
    if (evidence.forwarded && batch->forwarded.size() == batch->requests.size() &&
        subtract_windows(evidence.previous, batch->previous) && subtract_windows(evidence.previous, batch->forwarded) &&
        evidence.previous.isEmpty())
        batch->forwarded.append(*evidence.forwarded);
    batch->requests.append({entries[index].item.browser_set->urls, browser_launch_time});
    return batch;
}

void WorkspaceCoordinator::check_browser_tabs(BrowserCheck check) {
    if (check.id != generation || final_outcome == workspace_outcome::cancelled)
        return;
    const auto &entry = entries[check.step];
    const auto batch = *check.batch;
    background(
        [backend = backend, family = entry.browser_family, batch, token = run_token, placement = entry.item.placement,
         check = std::move(check)]() mutable {
            if (check.deadline.hasExpired() || token->load() != check.id)
                return std::pair{std::move(check), false};
            // Browsers flush asynchronously. Avoid parsing the same file on every poll.
            const QFileInfo file(foradeck::browser_tab_check_file(batch.before));
            const auto modified = file.lastModified().toMSecsSinceEpoch();
            const auto changed = file.filePath() != check.file || modified != check.modified ||
                                 file.size() != check.size || check.checked_count != batch.requests.size();
            // A locked file can become readable without any metadata change. Back off while waiting.
            if (changed || (modified > 0 && check.reread.hasExpired())) {
                check.reread_delay_ms = changed ? 500 : qMin(4000, check.reread_delay_ms * 2);
                check.reread = QDeadlineTimer(check.reread_delay_ms);
                check.checked_count = batch.requests.size();
                check.file = file.filePath();
                check.modified = modified;
                check.size = file.size();
                check.matches.reset();
                if (modified > 0) {
                    const auto counts = foradeck::browser_tab_counts(batch.before, check.file, batch.requests);
                    if (check.position < counts.size())
                        check.matches = counts[check.position];
                }
            }
            if (!check.matches)
                return std::pair{std::move(check), false};

            const auto desktop = backend->snapshot();
            auto windows = browser_windows(desktop, family);
            if (!subtract_windows(windows, batch.previous) || windows.size() != batch.requests.size())
                return std::pair{std::move(check), false};

            // A complete session can prove the tabs even when the native pairing is ambiguous.
            if (*check.matches != batch.requests[check.position].urls.size() || check.observe_only || !placement ||
                !desktop.can_place || batch.forwarded.size() != windows.size())
                return std::pair{std::move(check), true};
            auto others = batch.forwarded;
            const auto candidate = others.takeAt(check.position);
            if (!subtract_windows(windows, others))
                return std::pair{std::move(check), true};
            const auto &added = windows.front();
            // Do not move a replacement, a window the user has since moved, or a stale run's window.
            if (same_workspace_window(added, candidate) && !added.minimized && added.frame == candidate.frame &&
                added.maximized == candidate.maximized) {
                const auto *monitor = workspace_find_monitor(placement->monitor_id, desktop.monitors);
                if (monitor && !check.deadline.hasExpired() && token->load() == check.id) {
                    const auto frame = workspace_restore_frame(*placement, monitor->work_area);
                    check.attempted = true;
                    if (backend->place(added, frame, placement->maximized)) {
                        check.placement =
                            !placement->monitor_id.isEmpty() && monitor->id != placement->monitor_id
                                ? QCoreApplication::translate("Workspaces", "The saved monitor was unavailable.")
                                : QString{};
                        check.readback = PlacementCheck{check.id, check.step, added, frame, monitor->id, true};
                    } else
                        check.placement = QCoreApplication::translate("Workspaces", "Window placement was refused.");
                }
            }
            return std::pair{std::move(check), true};
        },
        [this](auto result) {
            auto &check = result.first;
            if (check.id != generation || final_outcome == workspace_outcome::cancelled)
                return;
            const auto expired = check.deadline.hasExpired();
            auto &step = steps[check.step];
            const bool reliable = result.second && (!expired || check.attempted);
            const bool complete = reliable && *check.matches == step.requested_tabs;
            if (reliable && (!step.tabs_observed || step.confirmed_tabs != *check.matches)) {
                step.tabs_observed = true;
                step.confirmed_tabs = *check.matches;
                step.tabs_ms = run_clock.elapsed();
                if (step.window_ms < 0)
                    step.window_ms = step.tabs_ms;
                if (!complete)
                    emit changed();
            }
            if (!complete && !expired) {
                // Once a partial count is reported, only a new session read can improve it.
                // Keep polling metadata without enumerating desktop windows for the same count.
                if (reliable)
                    check.matches.reset();
                constexpr int tab_poll_ms = 50;
                const auto delay = static_cast<int>(qMin<qint64>(tab_poll_ms, check.deadline.remainingTime()));
                QTimer::singleShot(delay, this, [this, check = std::move(check)] { check_browser_tabs(check); });
                return;
            }
            step.checking_tabs = false;
            step.duration_ms = run_clock.elapsed() - step.started_ms;
            if (complete) {
                step.browser_tabs_unconfirmed = false;
                const auto tabs = QCoreApplication::translate(
                    "Workspaces", "All requested addresses were verified in one new window.");
                if (check.attempted)
                    step.placement_attempted = true;
                step.detail = (tabs + ' ' + check.placement).trimmed();
                if (check.readback) {
                    step.checking_tabs = true;
                    emit changed();
                    verify_placement(std::move(*check.readback));
                    return;
                }
            } else {
                const auto message =
                    step.tabs_observed
                        ? QCoreApplication::translate(
                              "Workspaces", "Last verified %1 of %2 addresses. Check the browser before reopening.")
                              .arg(step.confirmed_tabs)
                              .arg(step.requested_tabs)
                        : QCoreApplication::translate("Workspaces",
                                                      "Could not verify tabs. Check the browser before reopening.");
                step.detail = (message + ' ' + check.placement).trimmed();
                late_checks.append(std::move(check));
            }
            verification_changed();
        });
}

void WorkspaceCoordinator::verification_changed() {
    if (phase == Phase::verifying &&
        std::ranges::none_of(steps, [](const auto &step) { return step.checking_tabs || step.checking_placement; }))
        finish(completed_outcome());
    else
        emit changed();
}

bool WorkspaceCoordinator::can_review_placement(qsizetype step) const {
    return !active() && !capturing() && final_outcome == workspace_outcome::partial && step >= 0 &&
           step < entries.size() && step < steps.size() && entries[step].handoff && entries[step].item.placement &&
           steps[step].opened && !steps[step].placement_attempted && !steps[step].placement_verified;
}

void WorkspaceCoordinator::review_placement(qsizetype step, placement_confirmation confirm) {
    if (!confirm || !can_review_placement(step))
        return;
    const auto id = generation;
    const auto &entry = entries[step];
    const auto maximized = entry.item.placement->maximized;
    const auto inspect = [backend = backend, id, step, expected = *entry.handoff, previous = entry.candidates,
                          executable = entry.executable,
                          placement = *entry.item.placement]() -> std::optional<PlacementCheck> {
        const auto desktop = backend->snapshot();
        const auto *monitor = workspace_find_monitor(placement.monitor_id, desktop.monitors);
        auto windows = workspace_matching_windows(desktop, executable);
        if (!desktop.can_place || !desktop.can_capture || !monitor || !subtract_windows(windows, previous) ||
            windows.size() != 1)
            return {};
        const auto &window = windows.front();
        if (!same_workspace_window(window, expected) || window.title.trimmed().isEmpty() || window.minimized ||
            window.frame != expected.frame || window.maximized != expected.maximized ||
            !distinguishable(window, desktop.windows))
            return {};
        const auto frame = workspace_restore_frame(placement, monitor->work_area);
        if (!frame.isValid())
            return {};
        return PlacementCheck{id, step, window, frame, monitor->id, true};
    };
    const auto pending = [this, id, step] {
        return id == generation && phase == Phase::verifying && steps[step].checking_placement;
    };
    const auto stale = [this, step] {
        entries[step].handoff.reset();
        auto &report = steps[step];
        report.checking_placement = false;
        report.detail = QCoreApplication::translate("Workspaces", "The chosen window changed. Review it again.");
        verification_changed();
    };
    phase = Phase::verifying;
    final_outcome = workspace_outcome::none;
    steps[step].checking_placement = true;
    emit changed();
    if (!pending())
        return;
    background(inspect, [this, step, id, pending, stale, inspect, maximized,
                         confirm = std::move(confirm)](const auto &preview) {
        if (!pending())
            return;
        if (!preview)
            return stale();
        const auto accepted = confirm(preview->window, preview->monitor, preview->frame, maximized);
        if (!pending())
            return;
        if (!accepted) {
            steps[step].checking_placement = false;
            verification_changed();
            return;
        }
        background(
            [backend = backend, inspect, preview, token = run_token, id, maximized] {
                auto check = inspect();
                if (!check || check->window.title != preview->window.title || check->monitor != preview->monitor ||
                    check->frame != preview->frame || token->load() != id)
                    return std::pair{std::optional<PlacementCheck>{}, false};
                const auto placed = backend->place(check->window, check->frame, maximized);
                return std::pair{std::move(check), placed};
            },
            [this, step, pending, stale](auto result) {
                if (!pending())
                    return;
                if (!result.first)
                    return stale();
                auto &report = steps[step];
                report.placement_approved = true;
                report.placement_attempted = true;
                report.detail = QCoreApplication::translate("Workspaces", "Window selected manually.");
                if (result.second) {
                    verify_placement(std::move(*result.first));
                    return;
                }
                report.checking_placement = false;
                report.detail += ' ' + QCoreApplication::translate("Workspaces", "Window placement was refused.");
                verification_changed();
            });
    });
}

void WorkspaceCoordinator::recheck_tabs() {
    if (!can_recheck_tabs() || capturing())
        return;
    phase = Phase::verifying;
    final_outcome = workspace_outcome::none;
    auto checks = std::exchange(late_checks, {});
    for (auto &check : checks) {
        steps[check.step].checking_tabs = true;
        // A manual recheck can verify a late snapshot. Never launch, activate or move a window here.
        check.observe_only = true;
        check.deadline = QDeadlineTimer(tab_timeout_ms);
        check.checked_count = 0;
        check_browser_tabs(std::move(check));
    }
    emit changed();
}

void WorkspaceCoordinator::set_condition_probe(workspace_probe probe) {
    if (!active())
        probe_condition = std::move(probe);
}

bool WorkspaceCoordinator::awaiting_readiness() const {
    return phase == Phase::running && readiness && readiness->source == index && steps[index].condition_manual &&
           !readiness->confirmed;
}

void WorkspaceCoordinator::confirm_readiness(const quint64 id, const bool ready) {
    if (id != generation || !awaiting_readiness())
        return;
    finish_readiness(ready, ready ? QCoreApplication::translate("Automation", "Confirmed manually for this run.")
                                  : QCoreApplication::translate("Automation", "Manual confirmation was declined."));
}

void WorkspaceCoordinator::check_readiness() {
    const auto id = generation;
    const auto step = index;
    if (readiness->deadline.hasExpired()) {
        finish_readiness(false, {});
        return;
    }
    background(
        [window = readiness->window, condition = *entries[step].item.condition, probe = probe_condition,
         allow_press = !steps[step].condition_invoked, token = run_token, id, deadline = readiness->deadline] {
            return probe(window, condition, allow_press,
                         [token, id, deadline] { return token->load() == id && !deadline.hasExpired(); });
        },
        [this, id, step](const workspace_observation result) {
            if (!current(id, step))
                return;
            if (result == workspace_observation::ready) {
                finish_readiness(true, QCoreApplication::translate("Automation", "Readiness verified."));
                return;
            }
            if (result == workspace_observation::failed || result == workspace_observation::unavailable) {
                finish_readiness(
                    false, QCoreApplication::translate(
                               "Automation",
                               "Could not verify the selected window or action. Record again or use a manual check."));
                return;
            }
            if (result == workspace_observation::invoked) {
                steps[index].condition_invoked = true;
                update_step(workspace_step_state::checking,
                            QCoreApplication::translate(
                                "Automation",
                                "Button invoked once. Waiting for the selected status. Enter any code in the client."));
            }
            QTimer::singleShot(350, this, [this, id, step] {
                if (current(id, step))
                    check_readiness();
            });
        });
}

void WorkspaceCoordinator::finish_readiness(const bool ready, const QString &message) {
    const auto expired = readiness->deadline.hasExpired();
    readiness->confirmed = ready && !expired;
    auto &step = steps[index];
    step.condition_confirmed = readiness->confirmed;
    step.condition_ms = run_clock.elapsed();
    const auto reason =
        expired ? QCoreApplication::translate(
                      "Automation", "Readiness timed out. Check the client, button and status before trying again.")
                : message;
    complete_step(readiness->confirmed ? readiness->original_state : workspace_step_state::failed,
                  (readiness->original_detail + ' ' + reason).trimmed());
}

std::function<bool()> WorkspaceCoordinator::readiness_guard() const {
    if (phase != Phase::running || index >= entries.size() || !entries[index].item.requires_ready)
        return {};
    if (!readiness || !readiness->confirmed)
        return [] { return false; };
    const auto source = readiness->source;
    // The launcher may be queued behind a catalog write. Check again on the worker, without invoking the button.
    return [window = readiness->window, condition = *entries[source].item.condition,
            manual = steps[source].condition_manual, probe = probe_condition, token = run_token, id = generation] {
        const auto current = [token, id] { return token->load() == id; };
        return current() && (manual || probe(window, condition, false, current) == workspace_observation::ready) &&
               current();
    };
}

void WorkspaceCoordinator::block_dependent() {
    if (readiness)
        readiness->confirmed = false;
    complete_step(
        workspace_step_state::skipped,
        QCoreApplication::translate("Automation", "Readiness was not confirmed or was lost. No request was sent."));
}

void WorkspaceCoordinator::complete_step(const workspace_step_state state, const QString &detail) {
    if (const auto &condition = entries[index].item.condition;
        condition && !readiness && (steps[index].opened || steps[index].reused)) {
        const auto id = generation;
        const auto step = index;
        const auto timeout = condition->timeout_seconds;
        readiness = Readiness{step, target_window, state, detail, QDeadlineTimer(timeout * 1000)};
        const auto manual = steps[index].condition_manual;
        update_step(workspace_step_state::checking,
                    manual ? QCoreApplication::translate("Automation", "Confirm readiness in the client for this run.")
                           : QCoreApplication::translate("Automation", "Waiting for the selected client status."));
        if (!current(id, step))
            return;
        QTimer::singleShot(timeout * 1000, this, [this, id, step] {
            if (current(id, step))
                finish_readiness(false, QCoreApplication::translate("Automation", "Readiness timed out."));
        });
        if (manual) {
            emit readiness_requested(id, steps[index].label, timeout);
        } else if (steps[index].window_ms < 0) {
            finish_readiness(false, QCoreApplication::translate("Automation", "No unique client window was verified."));
        } else {
            check_readiness();
        }
        return;
    }
    steps[index].duration_ms = step_clock.elapsed();
    const auto id = generation;
    const auto step = index;
    auto message = detail;
    if (entries[index].item.browser_set && steps[index].opened) {
        steps[index].browser_tabs_unconfirmed = !entries[index].item.browser_set->private_window;
        const auto accepted = QCoreApplication::translate(
            "Workspaces", "Browser launch request accepted. Opening the links remains unconfirmed.");
        message = (accepted + ' ' + detail).trimmed();
        if (browser_evidence) {
            const auto batch = record_browser_launch(std::move(*browser_evidence));
            browser_evidence.reset();
            if (batch) {
                steps[index].checking_tabs = true;
                BrowserCheck check{id, step, batch, batch->requests.size() - 1, detail, QDeadlineTimer(tab_timeout_ms)};
                // Queue the next resource before the initial session read on our serial executor.
                QTimer::singleShot(
                    0, this, [this, check = std::move(check)]() mutable { check_browser_tabs(std::move(check)); });
            }
        }
    }
    update_step(state, message);
    if (!current(id, step))
        return;
    ++index;
    next();
}

void WorkspaceCoordinator::finish(const workspace_outcome outcome) {
    browser_evidence.reset();
    browser_batches.clear();
    launch_timer.stop();
    launch_request = 0;
    if (request_token)
        request_token->store(0);
    request_token.reset();
    if (outcome == workspace_outcome::cancelled) {
        run_token->store(0);
        late_checks.clear();
    }
    phase = Phase::idle;
    total_duration = run_clock.elapsed();
    final_outcome = outcome;
    if (outcome == workspace_outcome::cancelled)
        for (auto &step : steps) {
            if (step.checking_tabs || step.checking_placement) {
                step.checking_tabs = false;
                step.checking_placement = false;
                step.duration_ms = total_duration - step.started_ms;
                step.detail =
                    QCoreApplication::translate("Workspaces", "Verification cancelled. Open windows stay open.");
            }
        }
    emit changed();
}

QJsonObject WorkspaceCoordinator::diagnostics() const {
    QJsonArray rows;
    for (const auto &step : steps) {
        QJsonObject row{{"status", static_cast<int>(step.state)},
                        {"duration_ms", step.duration_ms},
                        {"opened", step.opened},
                        {"reused", step.reused},
                        {"activation_failed", step.activation_failed},
                        {"placement_requested", step.placement_requested},
                        {"placement_attempted", step.placement_attempted},
                        {"placement_verified", step.placement_verified},
                        {"checking_tabs", step.checking_tabs},
                        {"requested_tabs", step.requested_tabs},
                        {"tabs_unconfirmed", step.browser_tabs_unconfirmed}};
        if (step.requires_ready)
            row.insert("requires_ready", true);
        if (step.placement_approved)
            row.insert("placement_approved", true);
        if (step.checking_placement)
            row.insert("checking_placement", true);
        if (step.condition_source) {
            row.insert("condition_confirmed", step.condition_confirmed);
            row.insert("condition_invoked", step.condition_invoked);
            row.insert("condition_manual", step.condition_manual);
        }
        if (step.tabs_observed)
            row.insert("confirmed_tabs", step.confirmed_tabs);
        const auto timestamp = [&](const char *name, const qint64 value) {
            if (value >= 0)
                row.insert(name, value);
        };
        timestamp("started_ms", step.started_ms);
        timestamp("requested_ms", step.requested_ms);
        timestamp("accepted_ms", step.accepted_ms);
        timestamp("window_ms", step.window_ms);
        timestamp("condition_ms", step.condition_ms);
        timestamp("placement_ms", step.placement_ms);
        timestamp("tabs_ms", step.tabs_ms);
        rows.append(row);
    }
    return {{"format", 1},
            {"run_id", QString::number(generation)},
            {"duration_ms", active() ? run_clock.elapsed() : total_duration},
            {"outcome", static_cast<int>(final_outcome)},
            {"steps", rows}};
}

void WorkspaceCoordinator::cancel() {
    if (!active())
        return;
    for (qsizetype position = index; position < steps.size(); ++position) {
        auto &step = steps[position];
        if (step.state != workspace_step_state::disabled && step.state != workspace_step_state::skipped) {
            step.state = workspace_step_state::cancelled;
            step.detail = QCoreApplication::translate("Workspaces", "Run cancelled. Open applications stay open.");
        }
    }
    finish(workspace_outcome::cancelled);
}

QString workspace_item_label(const workspace_item &item, const QVector<app_record> &applications) {
    if (item.kind != workspace_item_kind::application)
        return item.display_name.isEmpty() ? item.target : item.display_name;
    const auto app = std::ranges::find(applications, item.application_id, &app_record::id);
    if (item.browser_set) {
        const auto browser = item.display_name.isEmpty() && app != applications.cend() ? app->name : item.display_name;
        const auto count = static_cast<int>(item.browser_set->urls.size());
        return (count == 1 ? QCoreApplication::translate("Workspaces", "%1 · 1 web link")
                           : QCoreApplication::translate("Workspaces", "%1 · %n web links", nullptr, count))
            .arg(browser);
    }
    return app != applications.cend()    ? app->name
           : item.display_name.isEmpty() ? QCoreApplication::translate("Workspaces", "Missing application")
                                         : item.display_name;
}

QString workspace_step_text(const workspace_step_state state) {
    switch (state) {
    case workspace_step_state::pending:
        return QCoreApplication::translate("Workspaces", "Pending");
    case workspace_step_state::disabled:
        return QCoreApplication::translate("Workspaces", "Disabled");
    case workspace_step_state::checking:
        return QCoreApplication::translate("Workspaces", "Checking");
    case workspace_step_state::launching:
        return QCoreApplication::translate("Workspaces", "Opening");
    case workspace_step_state::waiting:
        return QCoreApplication::translate("Workspaces", "Waiting for window");
    case workspace_step_state::positioning:
        return QCoreApplication::translate("Workspaces", "Positioning window");
    case workspace_step_state::opened:
        return QCoreApplication::translate("Workspaces", "Open request accepted");
    case workspace_step_state::ready:
        return QCoreApplication::translate("Workspaces", "Window ready");
    case workspace_step_state::reused:
        return QCoreApplication::translate("Workspaces", "Reused existing window");
    case workspace_step_state::positioned:
        return QCoreApplication::translate("Workspaces", "Window positioned");
    case workspace_step_state::unverified:
        return QCoreApplication::translate("Workspaces", "Unverified");
    case workspace_step_state::skipped:
        return QCoreApplication::translate("Workspaces", "Skipped");
    case workspace_step_state::failed:
        return QCoreApplication::translate("Workspaces", "Failed");
    case workspace_step_state::cancelled:
        return QCoreApplication::translate("Workspaces", "Cancelled");
    }
    return {};
}

QString workspace_outcome_text(const workspace_outcome outcome) {
    switch (outcome) {
    case workspace_outcome::none:
        return {};
    case workspace_outcome::completed:
        return QCoreApplication::translate("Workspaces", "Workspace run finished");
    case workspace_outcome::partial:
        return QCoreApplication::translate("Workspaces", "Workspace run finished with issues");
    case workspace_outcome::failed:
        return QCoreApplication::translate("Workspaces", "Workspace failed");
    case workspace_outcome::cancelled:
        return QCoreApplication::translate("Workspaces", "Workspace cancelled");
    }
    return {};
}
