#ifndef FORADECK_DESKTOP_DOCUMENT_REVIEW_H
#define FORADECK_DESKTOP_DOCUMENT_REVIEW_H

class DesktopService;
class QWidget;
struct file_match;

void review_reports(DesktopService &service, QWidget *parent);
void related_documents(DesktopService &service, QWidget *parent, const file_match &selected);

#endif
