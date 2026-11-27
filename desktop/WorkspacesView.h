#pragma once

#include <QVector>

struct ui_context;
struct workspace_capture_candidate;
class QWidget;
class DesktopService;

QWidget *workspaces_view(const ui_context &context, QWidget *parent);
void show_workspace_capture(DesktopService &service, const ui_context &context, QWidget *parent,
                            const QVector<workspace_capture_candidate> &candidates);
