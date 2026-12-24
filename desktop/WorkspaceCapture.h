#pragma once

#include "BrowserSession.h"
#include "CatalogTypes.h"
#include "WorkspaceWindowBackend.h"

struct workspace_capture_candidate {
    workspace_window window;
    std::optional<workspace_item> item;
    QVector<workspace_item> launch_options;
    std::optional<workspace_placement> window_placement;
    QString issue;
};

struct workspace_capture_review {
    workspace_record draft;
    QVector<int> origins;
    QHash<int, workspace_item> previous;

    bool merge(const QVector<workspace_item> &selected, const QVector<int> &rows);
};

QString workspace_executable(const app_record &app);
bool workspace_can_reuse(const app_record &app, const QString &profile);
QVector<workspace_window> workspace_matching_windows(const workspace_desktop &desktop, const QString &executable);
QVector<workspace_capture_candidate> workspace_capture(const workspace_desktop &desktop,
                                                       const QVector<app_record> &applications);
QString workspace_browser_family(const workspace_window &window);
QVector<qsizetype> workspace_browser_snapshots(const workspace_window &window,
                                               const QVector<browser_capture_window> &snapshots);
std::optional<workspace_placement> workspace_capture_placement(const workspace_window &window,
                                                               const QVector<workspace_monitor> &monitors);
const workspace_monitor *workspace_find_monitor(const QString &id, const QVector<workspace_monitor> &monitors);
QString workspace_monitor_label(const QString &id, const QVector<workspace_monitor> &monitors);
QRect workspace_restore_frame(const workspace_placement &placement, const QRect &area);
