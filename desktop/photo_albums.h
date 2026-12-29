#ifndef FORADECK_DESKTOP_PHOTO_ALBUMS_H
#define FORADECK_DESKTOP_PHOTO_ALBUMS_H

#include "Archive.h"

class DesktopService;
class QWidget;

void choose_photo_album(DesktopService &service, QWidget *parent, archive::report comparison,
                        std::function<void(const archive::folder &, const archive::folder &)> chosen);

#endif
