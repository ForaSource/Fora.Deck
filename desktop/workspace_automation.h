#pragma once

#include <functional>

#include "WorkspaceTypes.h"

class DesktopService;
class QWidget;
struct ui_context;

using workspace_resource_editor = std::function<std::optional<workspace_item>(QWidget *, workspace_item_kind, bool)>;

bool record_workspace_actions(DesktopService &service, const ui_context &context, QWidget *parent,
                              workspace_record &workspace, const workspace_resource_editor &edit);
QString workspace_action_label(const workspace_item &item);
void monitor_workspace_permissions(DesktopService &service);
bool confirm_workspace_automation(DesktopService &service, QWidget *parent, quint64 run_id);
void request_workspace_readiness(DesktopService &service, QWidget *parent, quint64 run_id, const QString &client,
                                 int timeout_seconds);
void schedule_login_workspace(DesktopService &service);
qint64 login_workspace_id(const DesktopService &service);
bool set_login_workspace(DesktopService &service, QWidget *parent, qint64 workspace_id,
                         const std::function<bool()> &still_allowed = {});
