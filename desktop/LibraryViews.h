#ifndef FORADECK_LIBRARY_VIEWS_H
#define FORADECK_LIBRARY_VIEWS_H

#include "UiRegistry.h"

class DesktopService;
class QMenu;
class QPushButton;
class QTreeView;

struct library_icon_style {
    QString symbol = QStringLiteral("workspaces");
    int hue = -1;

    bool operator==(const library_icon_style &) const = default;
    QIcon icon(const QWidget &owner) const;
    static library_icon_style workspace(const QSettings &settings, qint64 id);
    void add_choices(QMenu &menu, const QWidget &owner, bool workspace_options = false);
};

QWidget *empty_card(const QString &title, const QString &hint, const QString &icon_name);
QPushButton *task_button(const QSettings &settings, const QString &title, const QString &hint, const QString &icon);
QString navigation_section(const QString &section);
void setup_application_rows(QTreeView &view, DesktopService *running_service = nullptr);
void register_library_views(UiRegistry &registry);

#endif
