#pragma once

#include <functional>

#include "WorkspaceWindowBackend.h"

enum class workspace_observation { unavailable, waiting, invoked, ready, failed };

struct workspace_selection {
    workspace_window window;
    QString window_class;
    QString window_id;
    workspace_control control;
};

using workspace_probe = std::function<workspace_observation(const workspace_window &, const workspace_condition &, bool,
                                                            const std::function<bool()> &)>;

QString workspace_application_key(const QString &executable);
std::optional<workspace_selection> pick_workspace_control(const QString &executable, bool button,
                                                          std::optional<QPoint> physical_point = std::nullopt,
                                                          QString *issue = nullptr);
workspace_observation inspect_workspace_condition(const workspace_window &window, const workspace_condition &condition,
                                                  bool allow_press, const std::function<bool()> &current);

#ifdef Q_OS_WIN
workspace_window workspace_action_window(quintptr handle);
bool valid_workspace_action_window(const workspace_window &window);
#endif
