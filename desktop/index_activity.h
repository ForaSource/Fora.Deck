#ifndef FORADECK_INDEX_ACTIVITY_H
#define FORADECK_INDEX_ACTIVITY_H

#include <QString>

namespace content_queue {
struct job;
}
class DesktopService;
class QWidget;
class QPushButton;
namespace index_activity {
QString describe(const content_queue::job &item, bool paused);
void open(DesktopService &service, QWidget *parent);
QPushButton *action(DesktopService &service, QWidget *parent);
}
#endif
