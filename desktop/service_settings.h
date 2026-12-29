#ifndef FORADECK_SERVICE_SETTINGS_H
#define FORADECK_SERVICE_SETTINGS_H

#include <QtGlobal>

#include "MetadataService.h"

class DesktopService;
class QWidget;

namespace service_settings {
#ifdef Q_OS_WIN
void offer(DesktopService &service, metadata_service::entry source, QWidget *parent);
void append(DesktopService &service, QWidget *page);
#else
inline void offer(DesktopService &, metadata_service::entry, QWidget *) {
}
inline void append(DesktopService &, QWidget *) {
}
#endif
}
#endif
