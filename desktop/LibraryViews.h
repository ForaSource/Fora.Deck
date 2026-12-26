#ifndef FORADECK_LIBRARY_VIEWS_H
#define FORADECK_LIBRARY_VIEWS_H

#include "UiRegistry.h"

class DesktopService;
class QTreeView;

QWidget *empty_card(const QString &title, const QString &hint, const QString &icon_name);
QString navigation_section(const QString &section);
void setup_application_rows(QTreeView &view, DesktopService *running_service = nullptr);
void register_library_views(UiRegistry &registry);

#endif
