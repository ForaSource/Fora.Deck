#ifndef FORADECK_INDEX_ACTIVITY_H
#define FORADECK_INDEX_ACTIVITY_H

#include <QString>

namespace content_queue {
struct job;
}
class DesktopService;
class FileManager;
class QWidget;
class QPushButton;
namespace index_activity {
QString allocation(const FileManager &files);
QString consumption(const FileManager &files);
QString describe(const content_queue::job &item, bool paused);
void open(DesktopService &service, QWidget *parent);
QPushButton *action(DesktopService &service, QWidget *parent);
}
#endif
