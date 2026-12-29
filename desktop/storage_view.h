#ifndef FORADECK_STORAGE_VIEW_H
#define FORADECK_STORAGE_VIEW_H

class QAbstractButton;
class DesktopService;
class QWidget;

namespace storage_survey {
struct volume;
}

QAbstractButton *storage_volume_card(DesktopService &service, const storage_survey::volume &drive, QWidget *parent);
QWidget *storage_view(DesktopService &service, QWidget *parent);

#endif
