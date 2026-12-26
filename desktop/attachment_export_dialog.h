#ifndef FORADECK_ATTACHMENT_EXPORT_DIALOG_H
#define FORADECK_ATTACHMENT_EXPORT_DIALOG_H

#include "AttachmentExport.h"

class DesktopService;
class QWidget;

void export_attachments(DesktopService &service, QWidget *owner, const QVector<attachment_export::selection> &files);

#endif
