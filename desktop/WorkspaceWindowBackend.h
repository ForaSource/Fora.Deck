#pragma once

#include <limits>
#include <memory>
#include <optional>
#include <QRect>

#include "WorkspaceTypes.h"

struct workspace_monitor {
    QString id;
    QRect work_area;
    bool primary = false;
};

struct workspace_window {
    quintptr handle = 0;
    qint64 pid = 0;
    quint64 process_birth = 0;
    QString executable;
    QString title;
    QRect frame;
    bool maximized = false;
    bool minimized = false;
    std::optional<bool> unresponsive{};
    quint32 dpi = 0;
};

struct workspace_desktop {
    bool can_capture = false;
    bool can_place = false;
    QString limitation;
    QVector<workspace_monitor> monitors;
    QVector<workspace_window> windows;
};

class WorkspaceWindowBackend {
public:
    virtual ~WorkspaceWindowBackend() = default;
    virtual workspace_desktop snapshot() = 0;
    virtual bool activate(const workspace_window &window) = 0;
    virtual bool place(const workspace_window &window, const QRect &frame, bool maximized) = 0;
    virtual QVector<workspace_window> monitor_windows() { return snapshot().windows; }
    virtual bool activate_monitored(const workspace_window &window) { return activate(window); }
    virtual bool request_close(const workspace_window &) { return false; }
};

// Create on the GUI thread with the actual Qt platform name. Each owner serializes
// calls to its own instance on its background executor.
std::unique_ptr<WorkspaceWindowBackend> make_workspace_window_backend(const QString &qt_platform);

bool same_workspace_window(const workspace_window &left, const workspace_window &right);

inline bool unchanged_workspace_window(const workspace_window &expected, const workspace_window &current) {
    return same_workspace_window(expected, current) && !current.minimized && expected.title == current.title &&
           expected.frame == current.frame && expected.maximized == current.maximized && expected.dpi == current.dpi;
}

namespace workspace_detail {
struct x11_window {
    workspace_window window;
    QMargins decorations;
    bool maximized_horz = false;
    bool maximized_vert = false;
};

// Keep X11 policy independent of XCB so a refused move and a concurrent user move can be distinguished.
template <typename Allowed, typename ChangeState, typename Inspect, typename Move>
bool place_x11_window(const x11_window &original, const QRect &frame, bool maximize, Allowed allowed,
                      ChangeState change_state, Inspect inspect, Move move) {
    const auto valid_size = [](const QRect &client) {
        return client.isValid() && client.width() <= std::numeric_limits<quint16>::max() &&
               client.height() <= std::numeric_limits<quint16>::max();
    };
    const bool restoring = original.maximized_horz || original.maximized_vert;
    if (!valid_size(frame.marginsRemoved(original.decorations)) || !allowed(restoring))
        return false;
    auto normal = original;
    if (restoring) {
        if (!change_state(false, original.maximized_horz, original.maximized_vert))
            return false;
        const auto current = inspect(true);
        if (!current || current->maximized_horz || current->maximized_vert ||
            !same_workspace_window(original.window, current->window) || original.window.title != current->window.title)
            return false;
        normal = *current;
    }

    // Both the decorations and the allowed actions may change when the WM leaves maximized mode.
    const auto client = frame.marginsRemoved(normal.decorations);
    if (valid_size(client) && (!restoring || allowed(false)) && move(normal, client))
        return !maximize || (inspect(false) && change_state(true, true, true));

    if (restoring) {
        const auto current = inspect(false);
        if (current && !current->maximized_horz && !current->maximized_vert &&
            unchanged_workspace_window(normal.window, current->window))
            change_state(true, original.maximized_horz, original.maximized_vert);
    }
    return false;
}
}
