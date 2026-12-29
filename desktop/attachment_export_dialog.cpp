#include <QCheckBox>
#include <QDateTime>
#include <QFileDialog>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QLineEdit>
#include <QProgressBar>
#include <QtConcurrent/QtConcurrentRun>
#include <QTreeWidget>

#include "attachment_export_dialog.h"
#include "attachments.h"
#include "DesktopService.h"
#include "NotificationBanner.h"
#include "UiHelpers.h"

namespace {
using namespace ui_helpers;
class AttachmentExportDialog final : public QDialog {
    Q_DECLARE_TR_FUNCTIONS(AttachmentExportDialog)
    DesktopService &service;
    QVector<attachment_export::selection> files;
    attachment_export::plan plan;
    QLineEdit *parent_path = new QLineEdit;
    QLineEdit *name = new QLineEdit;
    QTreeWidget *names = new QTreeWidget;
    QLabel *details = label({}, "caption");
    QCheckBox *zip = new QCheckBox(tr("Create a ZIP instead of a folder"));
    QPushButton *choose = button(tr("Browse…"), "quiet", "folder");
    QPushButton *confirm = button(tr("Review copies"), "primary");
    QPushButton *close = button(tr("Cancel"), "quiet");
    QProgressBar *progress = new QProgressBar;
    NotificationBanner *notice;
    std::shared_ptr<std::atomic_bool> stop = std::make_shared<std::atomic_bool>(false);
    bool busy = false;

    void invalidate() {
        plan = {};
        names->clear();
        details->clear();
        confirm->setText(tr("Review copies"));
        confirm->setEnabled(!name->text().trimmed().isEmpty() && !parent_path->text().trimmed().isEmpty());
    }

    void running(bool value) {
        busy = value;
        progress->setVisible(value);
        for (auto *field : {parent_path, name})
            field->setEnabled(!value);
        choose->setEnabled(!value);
        zip->setEnabled(!value);
        confirm->setEnabled(!value);
        close->setEnabled(true);
    }

    void preview() {
        running(true);
        details->setText(tr("Checking files and destination…"));
        auto *watcher = new QFutureWatcher<attachment_export::plan>(this);
        connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
            auto checked = watcher->result();
            watcher->deleteLater();
            running(false);
            if (stop->load()) {
                reject();
                return;
            }
            if (!checked.error.isEmpty()) {
                details->clear();
                notice->show_message(checked.error);
                return;
            }
            plan = std::move(checked);
            names->clear();
            for (qsizetype i = 0; i < plan.files.size(); ++i) {
                const auto source = QDir::toNativeSeparators(plan.files.at(i).path);
                const auto &output = plan.names.at(i);
                auto *row = new QTreeWidgetItem(names, {source, output});
                row->setToolTip(0, source.toHtmlEscaped());
                row->setToolTip(1, output.toHtmlEscaped());
            }
            details->setText(
                tr("%1 files · %2\n%3")
                    .arg(plan.files.size())
                    .arg(QLocale().formattedDataSize(plan.total), QDir::toNativeSeparators(plan.destination())));
            confirm->setText(plan.zip ? tr("Create ZIP") : tr("Create folder"));
        });
        watcher->setFuture(QtConcurrent::run(
            [selection = files, parent = QDir::fromNativeSeparators(parent_path->text()), title = name->text(),
             archive = zip->isChecked()] { return attachment_export::prepare(selection, parent, title, archive); }));
    }

    void write_plan() {
        running(true);
        details->setText(tr("Copying and verifying…"));
        auto *watcher = new QFutureWatcher<attachment_export::outcome>(this);
        connect(watcher, &QFutureWatcherBase::finished, this, [this, watcher] {
            const auto outcome = watcher->result();
            watcher->deleteLater();
            running(false);
            if (files.isEmpty()) {
                // A stale export cannot be retried after the user edits or clears the set.
                QDialog::reject();
                return;
            }
            stop->store(false);
            if (!outcome.complete) {
                invalidate();
                details->setText(
                    tr("Verified copies · %1\n%2").arg(outcome.copied).arg(QDir::toNativeSeparators(outcome.path)));
                notice->show_message(outcome.error);
                return;
            }
            details->setText(tr("Copy ready · %1").arg(QDir::toNativeSeparators(outcome.path)));
            close->setText(tr("Close"));
            confirm->hide();
            parent_path->setReadOnly(true);
            name->setReadOnly(true);
            choose->hide();
            zip->setEnabled(false);
        });
        watcher->setFuture(QtConcurrent::run([selection = plan, cancel = stop] {
            return attachment_export::write(selection, {[cancel] { return cancel->load(); }, {}});
        }));
    }

    void reject() override {
        if (busy) {
            stop->store(true);
            close->setEnabled(false);
            details->setText(tr("Stopping after the current file…"));
        } else
            QDialog::reject();
    }

public:
    AttachmentExportDialog(DesktopService &owner, QWidget *parent, const QVector<attachment_export::selection> &items)
        : QDialog(parent), service(owner), files(items), notice(new NotificationBanner(owner.settings)) {
        setObjectName("export_attachments");
        setProperty("foradeckPluginProtected", true);
        setAttribute(Qt::WA_DeleteOnClose);
        setWindowTitle(tr("Create a copy to share"));
        ui_context context;
        context.settings = &owner.settings;
        prepare_dialog(this, context, {675, 580}, {400, 310});
        auto *outer = new QVBoxLayout(this);
        auto *contents = new QWidget;
        auto *body = settings_layout(contents, windowTitle());
        body->addWidget(label(tr("Check the output names before copying. Files with the same name get a number. "
                                 "Existing items will stay in place."),
                              "muted"));
        auto *row = new AdaptiveToolbar;
        parent_path->setObjectName("export_parent");
        parent_path->setPlaceholderText(tr("Destination folder"));
        parent_path->setAccessibleName(parent_path->placeholderText());
        row->addWidget(parent_path, 1);
        row->addWidget(choose);
        body->addLayout(row);
        name->setObjectName("export_name");
        name->setText(tr("Attachments %1").arg(QDateTime::currentDateTime().toString("yyyy-MM-dd hh-mm-ss")));
        name->setAccessibleName(tr("New name"));
        name->setMaxLength(255);
        body->addWidget(name);
        zip->setObjectName("export_zip");
        body->addWidget(zip);
        auto *limit = label(tr("ZIP is available for sets up to %1.")
                                .arg(QLocale().formattedDataSize(attachment_export::max_zip_bytes)),
                            "caption");
        body->addWidget(limit);
        zip->setVisible(attachment_export::zip_available());
        limit->setVisible(attachment_export::zip_available());
        names->setObjectName("export_names");
        names->setAccessibleName(tr("File names"));
        names->setHeaderLabels({tr("Original"), tr("Copy")});
        names->header()->setSectionResizeMode(QHeaderView::Stretch);
        names->setRootIsDecorated(false);
        names->setMinimumHeight(appearance::scaled(service.settings, 125));
        names->setTextElideMode(Qt::ElideMiddle);
        body->addWidget(names, 1);
        details->setObjectName("export_status");
        details->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        body->addWidget(details);
        outer->addWidget(ui_helpers::scroll(contents), 1);
        progress->setRange(0, 0);
        progress->hide();
        outer->addWidget(progress);
        outer->addWidget(notice);
        confirm->setObjectName("export_confirm");
        settings_actions(outer, {confirm, close});
        connect(&owner, &DesktopService::appearance_changed, notice, &NotificationBanner::refresh_appearance);
        connect(choose, &QPushButton::clicked, this, [this] {
            const auto destination =
                QFileDialog::getExistingDirectory(this, tr("Destination folder"), parent_path->text(),
                                                  QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
            if (!destination.isEmpty())
                parent_path->setText(QDir::toNativeSeparators(destination));
        });
        connect(close, &QPushButton::clicked, this, &AttachmentExportDialog::reject);
        connect(name, &QLineEdit::textChanged, this, &AttachmentExportDialog::invalidate);
        connect(parent_path, &QLineEdit::textChanged, this, &AttachmentExportDialog::invalidate);
        connect(zip, &QCheckBox::toggled, this, &AttachmentExportDialog::invalidate);
        connect(owner.attachments, &AttachmentSet::changed, this, [this] {
            files.clear();
            reject();
        });
        connect(&owner, &DesktopService::profile_state_changed, this, [this] {
            if (service.restart_required()) {
                files.clear();
                reject();
            }
        });
        connect(confirm, &QPushButton::clicked, this, [this] {
            if (busy || files.isEmpty() || service.profile_busy() || service.restart_required())
                return;
            if (plan.files.isEmpty())
                preview();
            else
                write_plan();
        });
        invalidate();
    }

    ~AttachmentExportDialog() override { stop->store(true); }
};
}

void export_attachments(DesktopService &service, QWidget *owner, const QVector<attachment_export::selection> &files) {
    if (!files.isEmpty() && !service.profile_busy() && !service.restart_required())
        (new AttachmentExportDialog(service, owner, files))->open();
}
