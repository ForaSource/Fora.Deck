#ifndef FORADECK_EDITORS_H
#define FORADECK_EDITORS_H

#include <QDialog>

#include "UiRegistry.h"

class CatalogWriteDialog final : public QDialog {
public:
    using QDialog::QDialog;
    bool writing = false;

    void reject() override {
        // A queued transaction cannot be cancelled by closing the form.
        if (!writing)
            QDialog::reject();
    }
};

class DesktopService;
void register_editors(UiRegistry &registry);
void edit_application(DesktopService &service, qint64 id, QWidget *parent, const QString &focus_field = {});
qint64 add_application_from_file(DesktopService &service, const QString &path, QWidget *parent);
void confirm_application_termination(DesktopService &service, qint64 id, QWidget *parent);

#endif
