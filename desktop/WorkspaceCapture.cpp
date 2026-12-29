#include <algorithm>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QSet>

#include "Application.h"
#include "workspace_action.h"
#include "WorkspaceCapture.h"

bool workspace_capture_review::merge(const QVector<workspace_item> &selected, const QVector<int> &rows) {
    if (selected.size() != rows.size() || draft.items.size() != origins.size())
        return false;
    const auto has_rule = std::ranges::any_of(draft.items, [](const auto &item) { return item.condition.has_value(); });
    // A changed capture selection must not silently replace the client that established the dependency.
    for (qsizetype i = 0; i < origins.size(); ++i) {
        if (origins[i] < 0 || !draft.items[i].condition)
            continue;
        const auto row = rows.indexOf(origins[i]);
        if (row < 0 || selected[row] != previous.value(origins[i]))
            return false;
    }
    // Manual additions have no native row and survive changes to the capture selection.
    for (auto i = origins.size(); i-- > 0;)
        if (origins[i] >= 0 && !rows.contains(origins[i])) {
            draft.items.removeAt(i);
            origins.removeAt(i);
        }
    QHash<int, workspace_item> current;
    for (qsizetype i = 0; i < rows.size(); ++i) {
        const auto source = rows[i];
        const auto index = origins.indexOf(source);
        const auto &item = selected[i];
        if (index < 0) {
            auto next = item;
            next.requires_ready = has_rule;
            draft.items.append(next);
            origins.append(source);
        } else if (previous.value(source) != item) {
            auto &edited = draft.items[index];
            if (edited.application_id != item.application_id) {
                auto next = item;
                next.enabled = edited.enabled;
                next.requires_ready = edited.requires_ready;
                edited = std::move(next);
            } else {
                edited.browser_set = item.browser_set;
                edited.launch_profile = item.launch_profile;
                edited.reuse_existing = item.reuse_existing;
            }
        }
        current.insert(source, item);
    }
    previous = std::move(current);
    return true;
}

namespace {
QString executable_key(QString canonical) {
    canonical = QDir::fromNativeSeparators(canonical);
#ifdef Q_OS_WIN
    canonical = canonical.toCaseFolded();
#endif
    return canonical;
}

QString canonical_executable(const QString &path) {
    return path.isEmpty() ? QString{} : executable_key(QFileInfo(path).canonicalFilePath());
}

const workspace_monitor *monitor_for_frame(const QRect &frame, const QVector<workspace_monitor> &monitors) {
    const workspace_monitor *best = nullptr;
    qint64 largest = 0;
    for (const auto &monitor : monitors) {
        const auto overlap = monitor.work_area.intersected(frame);
        const auto area = qint64(overlap.width()) * overlap.height();
        if (area > largest) {
            largest = area;
            best = &monitor;
        }
    }
    return best;
}

QString browser_caption(const QString &text) {
    return text.simplified().normalized(QString::NormalizationForm_C).toCaseFolded();
}

bool browser_title_matches(const QString &caption, const browser_capture_window &window) {
    if (caption.isEmpty())
        return false;
    if (caption == browser_caption(window.title))
        return true;
    const auto active = browser_caption(window.active_title);
    if (active.isEmpty())
        return false;
    const auto suffix = window.family == "firefox"    ? QStringLiteral("mozilla firefox")
                        : window.family == "edge"     ? QStringLiteral("microsoft edge")
                        : window.family == "brave"    ? QStringLiteral("brave")
                        : window.family == "opera"    ? QStringLiteral("opera")
                        : window.family == "opera-gx" ? QStringLiteral("opera gx")
                                                      : QStringLiteral("google chrome");
    return caption == active || caption == active + " - " + suffix || caption == active + " — " + suffix;
}
}

QString workspace_application_key(const QString &executable) {
    if (executable.isEmpty())
        return {};
    const auto path = QDir::fromNativeSeparators(executable).toCaseFolded();
    return QString::fromLatin1(QCryptographicHash::hash(path.toUtf8(), QCryptographicHash::Sha256).toHex());
}

bool same_workspace_window(const workspace_window &left, const workspace_window &right) {
    return left.handle && left.handle == right.handle && left.pid > 0 && left.pid == right.pid && left.process_birth &&
           left.process_birth == right.process_birth && !left.executable.isEmpty() &&
           left.executable == right.executable;
}

QString workspace_executable(const app_record &app) {
    const auto kind = Application::target_kind(app);
    if (kind == "executable" || kind == "steam")
        return canonical_executable(Application::process_path(app));
    if (kind == "desktop") {
        try {
            return canonical_executable(Application::resolve_application(app.path).executable_path);
        } catch (const std::exception &) {
            return {};
        }
    }
    return {};
}

bool workspace_can_reuse(const app_record &app, const QString &profile) {
    const auto selected = profile.isEmpty() ? app.default_launch_profile : profile;
    if ((!selected.isEmpty() && selected != "configured") || !app.arguments.trimmed().isEmpty() ||
        (!app.working_directory.isEmpty() && app.working_directory != QFileInfo(app.path).absolutePath()) ||
        !Application::launch_modes(app).isEmpty() || Application::target_kind(app) == "steam")
        return false;
    if (Application::target_kind(app) != "desktop")
        return true;
    auto command = QProcess::splitCommand(Application::configured_arguments(app));
    if (command.isEmpty())
        return false;
    command.removeFirst();
    return std::all_of(command.cbegin(), command.cend(),
                       [](const QString &arg) { return arg == "%f" || arg == "%F" || arg == "%u" || arg == "%U"; });
}

QVector<workspace_window> workspace_matching_windows(const workspace_desktop &desktop, const QString &executable) {
    QVector<workspace_window> matches;
    if (desktop.can_capture && !executable.isEmpty())
        for (const auto &window : desktop.windows)
            if (window.handle && window.pid > 0 && window.process_birth && !window.minimized &&
                executable_key(window.executable) == executable)
                matches.append(window);
    return matches;
}

QVector<workspace_capture_candidate> workspace_capture(const workspace_desktop &desktop,
                                                       const QVector<app_record> &applications) {
    if (!desktop.can_capture)
        return {};
    QHash<QString, QVector<const app_record *>> by_executable;
    for (const auto &app : applications) {
        const auto executable = workspace_executable(app);
        if (executable.isEmpty())
            continue;
#ifdef Q_OS_LINUX
        // A window identifies the interpreter, not the script in the current desktop entry.
        if (Application::target_kind(app) == "desktop") {
            auto resolved = app;
            resolved.executable_path = executable;
            if (Application::observation_path(resolved) != executable)
                continue;
        }
#endif
        by_executable[executable].append(&app);
    }
    QVector<workspace_capture_candidate> candidates;
    for (const auto &window : desktop.windows) {
        workspace_capture_candidate row;
        row.window = window;
        const auto matching_apps = by_executable.value(executable_key(window.executable));
        if (!window.handle || window.pid <= 0 || !window.process_birth || window.minimized ||
            window.executable.isEmpty()) {
            row.issue = QCoreApplication::translate("Workspaces", "Window identity could not be verified");
            row.window.executable.clear();
        } else {
            if (desktop.can_place)
                row.window_placement = workspace_capture_placement(window, desktop.monitors);
            if (matching_apps.isEmpty())
                row.issue = QCoreApplication::translate("Workspaces", "No matching library entry");
            const bool automatic = matching_apps.size() == 1;
            for (const auto *app : matching_apps) {
                workspace_item item;
                item.application_id = app->id;
                item.display_name = app->name.left(256);
                item.display_name.removeIf([](const QChar c) { return c.category() == QChar::Other_Control; });
                item.placement = row.window_placement;
                if (automatic)
                    row.item = std::move(item);
                else
                    row.launch_options.append(std::move(item));
            }
        }
        candidates.append(std::move(row));
    }
    return candidates;
}

QString workspace_browser_family(const workspace_window &window) {
    app_record app;
    app.path = window.executable;
    app.target_kind = QStringLiteral("executable");
    return Application::browser_family(app);
}

QVector<qsizetype> workspace_browser_snapshots(const workspace_window &window,
                                               const QVector<browser_capture_window> &snapshots) {
    const auto family = workspace_browser_family(window);
    const auto caption = browser_caption(window.title);
    QVector<qsizetype> options;
    if (family.isEmpty())
        return options;
    QSet<qsizetype> title_matches;
    for (qsizetype index = 0; index < snapshots.size(); ++index) {
        const auto &snapshot = snapshots[index];
        if (snapshot.family != family || snapshot.links.isEmpty())
            continue;
        options.append(index);
        if (browser_title_matches(caption, snapshot))
            title_matches.insert(index);
    }
    // Titles can recur across profiles and saved windows may already be closed. Rank the choices without assigning one.
    std::stable_sort(options.begin(), options.end(), [&](const auto left, const auto right) {
        if (title_matches.contains(left) != title_matches.contains(right))
            return title_matches.contains(left);
        return foradeck::newer_browser_window(snapshots[left], snapshots[right]);
    });
    return options;
}

std::optional<workspace_placement> workspace_capture_placement(const workspace_window &window,
                                                               const QVector<workspace_monitor> &monitors) {
    const auto *monitor = monitor_for_frame(window.frame, monitors);
    if (!monitor || window.minimized)
        return std::nullopt;
    const auto &area = monitor->work_area;
    const auto frame = window.frame.intersected(area);
    if (window.maximized)
        return workspace_placement{monitor->id, {0, 0, 1, 1}, true};
    return workspace_placement{monitor->id,
                               {double(frame.x() - area.x()) / area.width(),
                                double(frame.y() - area.y()) / area.height(), double(frame.width()) / area.width(),
                                double(frame.height()) / area.height()},
                               false};
}

const workspace_monitor *workspace_find_monitor(const QString &id, const QVector<workspace_monitor> &monitors) {
    const auto match = std::ranges::find(monitors, id, &workspace_monitor::id);
    if (match != monitors.cend() && match->work_area.isValid())
        return &*match;
    for (const auto &monitor : monitors)
        if (monitor.primary && monitor.work_area.isValid())
            return &monitor;
    for (const auto &monitor : monitors)
        if (monitor.work_area.isValid())
            return &monitor;
    return nullptr;
}

QString workspace_monitor_label(const QString &id, const QVector<workspace_monitor> &monitors) {
    const auto found = std::ranges::find(monitors, id, &workspace_monitor::id);
    if (found == monitors.cend())
        return QCoreApplication::translate("Workspaces", "Disconnected screen");
    if (found->primary)
        return QCoreApplication::translate("Workspaces", "Main screen");
    if (monitors.size() == 2) {
        const auto *main = workspace_find_monitor({}, monitors);
        if (main && main->primary) {
            const auto delta = found->work_area.center() - main->work_area.center();
            if (qAbs(delta.x()) > qAbs(delta.y()))
                return delta.x() < 0 ? QCoreApplication::translate("Workspaces", "Left screen")
                                     : QCoreApplication::translate("Workspaces", "Right screen");
            if (delta.y())
                return delta.y() < 0 ? QCoreApplication::translate("Workspaces", "Upper screen")
                                     : QCoreApplication::translate("Workspaces", "Lower screen");
        }
    }
    return QCoreApplication::translate("Workspaces", "Screen %1").arg(found - monitors.cbegin() + 1);
}

QRect workspace_restore_frame(const workspace_placement &placement, const QRect &area) {
    if (!area.isValid())
        return {};
    const auto &relative = placement.geometry;
    const auto width = qBound(qMin(160, area.width()), qRound(relative.width() * area.width()), area.width());
    const auto height = qBound(qMin(96, area.height()), qRound(relative.height() * area.height()), area.height());
    const auto x = qBound(0, qRound(relative.x() * area.width()), area.width() - width);
    const auto y = qBound(0, qRound(relative.y() * area.height()), area.height() - height);
    return {area.x() + x, area.y() + y, width, height};
}
