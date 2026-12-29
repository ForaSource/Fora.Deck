#ifndef FORADECK_ORGANIZER_VIEW_H
#define FORADECK_ORGANIZER_VIEW_H

class DesktopService;
class QWidget;
struct saved_filter;

QWidget *organizer_view(DesktopService &service, QWidget *parent);
void edit_collection(DesktopService &service, QWidget *parent, saved_filter record);
void save_current_search(DesktopService &service, QWidget *parent);

#endif
