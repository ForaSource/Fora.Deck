#include <memory>
#include <QApplication>
#include <QCoreApplication>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QInputDialog>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QTabWidget>

#include "ArchiveStorage.h"
#include "DesktopService.h"
#include "PathHelpers.h"
#include "ProfileView.h"
#include "UiHelpers.h"

namespace {
using namespace ui_helpers;

QString manifest_summary(const profile_manifest &manifest) {
    const auto created = QDateTime::fromString(manifest.created_utc, Qt::ISODateWithMs);
    QStringList lines{
        QCoreApplication::translate("Fora.Deck", "Created: %1")
            .arg(created.isValid() ? created.toLocalTime().toString(Qt::TextDate) : manifest.created_utc),
        QCoreApplication::translate("Fora.Deck", "Fora.Deck version: %1").arg(manifest.application_version),
        QCoreApplication::translate("Fora.Deck", "Database schema: %1").arg(manifest.schema_version)};
    lines.append(QCoreApplication::translate("Fora.Deck", "Backup format: %1").arg(manifest.format_version));
    const QList<QPair<QString, QString>> entities{
        {"applications", QCoreApplication::translate("Fora.Deck", "Applications: %1")},
        {"desktop_application", QCoreApplication::translate("Fora.Deck", "Application details: %1")},
        {"launch_target", QCoreApplication::translate("Fora.Deck", "Application targets: %1")},
        {"launch_configuration", QCoreApplication::translate("Fora.Deck", "Launch configurations: %1")},
        {"tags", QCoreApplication::translate("Fora.Deck", "Tags: %1")},
        {"application_alias", QCoreApplication::translate("Fora.Deck", "Search aliases: %1")},
        {"saved_filter", QCoreApplication::translate("Fora.Deck", "Saved filters: %1")},
        {"application_tags", QCoreApplication::translate("Fora.Deck", "Tag assignments: %1")},
        {"desktop_scenario", QCoreApplication::translate("Fora.Deck", "Scenarios: %1")},
        {"desktop_scenario_step", QCoreApplication::translate("Fora.Deck", "Scenario steps: %1")},
        {"workspace", QCoreApplication::translate("Workspaces", "Workspaces (%1)")},
        {"workspace_item", QCoreApplication::translate("Workspaces", "Workspace resources (%1)")},
        {"workspace_window", QCoreApplication::translate("Workspaces", "Saved window placements (%1)")},
        {"discovery_source", QCoreApplication::translate("Fora.Deck", "Discovery sources: %1")},
        {"history", QCoreApplication::translate("Fora.Deck", "Launch history entries: %1")},
        {"settings", QCoreApplication::translate("Fora.Deck", "Settings: %1")}};
    for (const auto &[key, text] : entities)
        if (manifest.counts.contains(key))
            lines.append(text.arg(manifest.counts.value(key)));
    for (auto it = manifest.counts.cbegin(); it != manifest.counts.cend(); ++it) {
        bool displayed = false;
        for (const auto &entity : entities)
            displayed = displayed || entity.first == it.key();
        if (!displayed)
            lines.append(it.key() + ": " + QString::number(it.value()));
    }
    return lines.join('\n');
}

void select_root_recovery(const ui_context &context, QWidget *const parent, QString old_root = {},
                          QString new_root = {}, const std::function<bool(const path_relocation &)> &transferred = {}) {
    auto *service = static_cast<DesktopService *>(context.service);
    if (old_root.isEmpty()) {
        bool accepted = false;
        old_root = QDir::fromNativeSeparators(
            QInputDialog::getText(parent, QCoreApplication::translate("Fora.Deck", "Recover moved folder"),
                                  QCoreApplication::translate("Fora.Deck", "Previous absolute folder path:"),
                                  QLineEdit::Normal, {}, &accepted));
        if (!accepted || old_root.isEmpty())
            return;
    }
    if (!QFileInfo(old_root).isAbsolute()) {
        service->notify(QCoreApplication::translate("Fora.Deck", "Enter an absolute path to the previous folder."));
        return;
    }
    if (new_root.isEmpty())
        new_root = QFileDialog::getExistingDirectory(
            parent, QCoreApplication::translate("Fora.Deck", "Select the replacement folder"));
    if (new_root.isEmpty())
        return;

    auto *dialog = new QDialog(parent);
    if (transferred)
        dialog->setObjectName("archive_path_recovery");
    dialog->setProperty("foradeckPluginProtected", true);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(QCoreApplication::translate("Fora.Deck", "Preview path recovery"));
    prepare_dialog(dialog, context, {1040, 600}, {640, 400});
    auto *layout = new QVBoxLayout(dialog);
    layout->addWidget(label(QCoreApplication::translate(
        "Fora.Deck", "Select the valid replacements to apply. Application IDs, arguments, tags, favorites, history, "
                     "and scenario steps are preserved.")));
    if (transferred) {
        layout->addWidget(
            label(QCoreApplication::translate("Fora.Deck", "Only checked files from this transfer are eligible. Choose "
                                                           "trusted applications. Nothing launches automatically.")));
#ifdef Q_OS_LINUX
        layout->addWidget(label(QCoreApplication::translate(
                                    "Fora.Deck", "Copies do not inherit executable permissions. Set permissions for "
                                                 "trusted programs on the destination and check the files again."),
                                "muted"));
#endif
    }
    auto *status = label(QCoreApplication::translate("Fora.Deck", "Checking replacement paths…"), "muted");
    layout->addWidget(status);
    auto *table = new QTableWidget(0, 6);
    table->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Path recovery preview"));
    table->setHorizontalHeaderLabels({QCoreApplication::translate("Fora.Deck", "Application"),
                                      QCoreApplication::translate("Fora.Deck", "Previous path"),
                                      QCoreApplication::translate("Fora.Deck", "Replacement path"),
                                      QCoreApplication::translate("Fora.Deck", "Previous working directory"),
                                      QCoreApplication::translate("Fora.Deck", "Replacement working directory"),
                                      QCoreApplication::translate("Fora.Deck", "Status")});
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setWordWrap(false);
    table->setTextElideMode(Qt::ElideMiddle);
    table->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    auto *header = table->horizontalHeader();
    header->setSectionResizeMode(QHeaderView::Interactive);
    const int base_width = appearance::scaled(service->settings, 160);
    for (int column = 0; column < table->columnCount(); ++column)
        header->resizeSection(column, qMax(base_width, header->sectionSizeHint(column)));
    header->setStretchLastSection(true);
    table->verticalHeader()->hide();
    layout->addWidget(table, 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Cancel)->setText(QCoreApplication::translate("Fora.Deck", "Cancel"));
    auto *apply =
        buttons->addButton(QCoreApplication::translate("Fora.Deck", "Apply selected"), QDialogButtonBox::AcceptRole);
    apply->setProperty("primary", true);
    apply->setEnabled(false);
    layout->addWidget(buttons);
    const auto request_id = std::make_shared<quint64>(0);
    const auto changes = std::make_shared<QVector<path_relocation>>();
    const auto update = [=] {
        qsizetype selected = 0;
        for (int row = 0; row < table->rowCount(); ++row)
            if (table->item(row, 0)->checkState() == Qt::Checked && changes->at(row).issue.isEmpty())
                ++selected;
        apply->setEnabled(selected > 0 && !service->profile_busy() && !service->restart_required() &&
                          !service->is_discovering() && !service->is_scenario_active());
        if (!changes->isEmpty())
            status->setText(QCoreApplication::translate("Fora.Deck", "Selected replacements: %1 of %2")
                                .arg(selected)
                                .arg(changes->size()));
    };
    QObject::connect(
        service, &DesktopService::paths_preview_ready, dialog,
        [=](const quint64 id, const QVector<path_relocation> &result) {
            if (id != *request_id)
                return;
            const QSignalBlocker blocker(table);
            *changes = result;
            table->setRowCount(static_cast<int>(result.size()));
            for (int row = 0; row < table->rowCount(); ++row) {
                const auto &change = result.at(row);
                const QStringList values{
                    change.name,
                    QDir::toNativeSeparators(change.old_path),
                    QDir::toNativeSeparators(change.new_path),
                    QDir::toNativeSeparators(change.old_directory),
                    QDir::toNativeSeparators(change.new_directory),
                    !change.issue.isEmpty() ? change.issue
                    : change.uses_existing_configuration
                        ? QCoreApplication::translate("Fora.Deck", "Uses existing launch configuration")
                        : QCoreApplication::translate("Fora.Deck", "Ready")};
                for (int column = 0; column < values.size(); ++column) {
                    auto *item = new QTableWidgetItem(values.at(column));
                    item->setToolTip(values.at(column).toHtmlEscaped());
                    if (column == 0) {
                        item->setCheckState(change.issue.isEmpty() && !transferred ? Qt::Checked : Qt::Unchecked);
                        if (!change.issue.isEmpty())
                            item->setFlags(item->flags() & ~Qt::ItemIsUserCheckable);
                    }
                    table->setItem(row, column, item);
                }
            }
            status->setText(QCoreApplication::translate("Fora.Deck", "No applications match this folder."));
            update();
        });
    QObject::connect(table, &QTableWidget::itemChanged, dialog, update);
    QObject::connect(service, &DesktopService::profile_state_changed, dialog, update);
    QObject::connect(service, &DesktopService::discovery_changed, dialog, update);
    QObject::connect(service, &DesktopService::scenario_changed, dialog, [=] { update(); });
    QObject::connect(service, &DesktopService::operation_changed, dialog, [=](const operation_result &result) {
        if (result.id == *request_id &&
            (result.state == operation_state::error || result.state == operation_state::cancelled))
            dialog->reject();
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, dialog, [=] {
        QVector<path_relocation> selected;
        for (int row = 0; row < table->rowCount(); ++row)
            if (table->item(row, 0)->checkState() == Qt::Checked && changes->at(row).issue.isEmpty())
                selected.append(changes->at(row));
        if (selected.isEmpty())
            return;
        if (service->recover_paths(selected, transferred))
            dialog->accept();
    });
    dialog->open();
    *request_id = service->preview_paths(old_root, new_root, transferred);
    if (!*request_id)
        dialog->reject();
}
}

void preview_transferred_paths(const ui_context &context, QWidget *parent, const archive::report &transfer) {
    using archive::task;
    if (!transfer.ready() || transfer.operation == task::compare || transfer.operation == task::duplicates ||
        (!transfer.transferred && transfer.operation != task::verify))
        return;
    const bool verification = transfer.operation == task::verify;
    const bool restore = transfer.operation == task::restore;
    const auto root = verification ? transfer.source : transfer.target;
    const auto destination = restore ? root.path : QDir(root.path).filePath("Files");
    const auto original = restore || verification ? QString{} : transfer.source.path;
    QHash<QString, archive::revision> checked;
    for (const auto &item : transfer.entries) {
        if (item.state == archive::status::copied)
            checked.insert(normalized_path(item.peer), item.other);
        else if (item.state == archive::status::verified)
            checked.insert(normalized_path(item.path), item.original);
    }
    if (checked.isEmpty())
        return;
    // Called on the catalog worker before preview and again inside the database transaction.
    select_root_recovery(context, parent, original, destination, [root, checked](const path_relocation &change) {
        const auto expected = checked.constFind(normalized_path(change.new_path));
        if (expected == checked.cend() || !archive::available(root) ||
            archive::storage::inspect_file(change.new_path) != *expected ||
            FileManager::content_volume(change.new_path) != root.volume)
            return false;
        if (!change.new_directory.isEmpty() && change.old_directory != change.new_directory) {
            const auto directory = archive::inspect_folder(change.new_directory);
            if (!directory.valid() || directory.volume != root.volume)
                return false;
        }
        return true;
    });
}

void select_profile_restore(const ui_context &context, QWidget *const parent) {
    auto *service = static_cast<DesktopService *>(context.service);
    const auto path = QFileDialog::getOpenFileName(
        parent, QCoreApplication::translate("Fora.Deck", "Select a profile backup"), {},
        QCoreApplication::translate("Fora.Deck", "Fora.Deck profile (%1)").arg("*.foradeckprofile *.xlprofile"));
    if (path.isEmpty())
        return;
    auto *dialog = new QDialog(parent);
    dialog->setProperty("foradeckPluginProtected", true);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(QCoreApplication::translate("Fora.Deck", "Restore complete profile"));
    prepare_dialog(dialog, context, {640, 540}, {440, 360});
    auto *layout = new QVBoxLayout(dialog);
    auto *file = label(QDir::toNativeSeparators(path), "muted");
    file->setTextFormat(Qt::PlainText);
    file->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    layout->addWidget(file);
    auto *summary = new QPlainTextEdit(QCoreApplication::translate("Fora.Deck", "Checking profile backup…"));
    summary->setReadOnly(true);
    summary->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Profile backup contents"));
    layout->addWidget(summary, 1);
    layout->addWidget(label(QCoreApplication::translate(
        "Fora.Deck",
        "Restore replaces the current library and settings. The current profile is preserved for recovery. "
        "Restart Fora.Deck afterward to apply the restored settings. Applications will not be launched.")));
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Cancel)->setText(QCoreApplication::translate("Fora.Deck", "Cancel"));
    auto *restore =
        buttons->addButton(QCoreApplication::translate("Fora.Deck", "Restore profile"), QDialogButtonBox::AcceptRole);
    restore->setProperty("danger", true);
    restore->setEnabled(false);
    layout->addWidget(buttons);
    const auto request_id = std::make_shared<quint64>(0);
    const auto fingerprint = std::make_shared<QByteArray>();
    const auto update = [=] {
        restore->setEnabled(!fingerprint->isEmpty() && !service->profile_busy() && !service->restart_required() &&
                            !service->is_discovering() && !service->is_scenario_active());
    };
    QObject::connect(service, &DesktopService::profile_preview_ready, dialog,
                     [=](const quint64 id, const QString &preview_path, const profile_manifest &manifest) {
                         if (id != *request_id || preview_path != path)
                             return;
                         *fingerprint = manifest.fingerprint;
                         summary->setPlainText(manifest_summary(manifest));
                         update();
                     });
    QObject::connect(service, &DesktopService::profile_state_changed, dialog, update);
    QObject::connect(service, &DesktopService::discovery_changed, dialog, update);
    QObject::connect(service, &DesktopService::scenario_changed, dialog, [=] { update(); });
    QObject::connect(service, &DesktopService::operation_changed, dialog, [=](const operation_result &result) {
        if (result.id == *request_id &&
            (result.state == operation_state::error || result.state == operation_state::cancelled))
            dialog->reject();
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    QObject::connect(buttons, &QDialogButtonBox::accepted, dialog, [=] {
        if (fingerprint->isEmpty())
            return;
        service->restore_profile(path, *fingerprint);
        dialog->accept();
    });
    dialog->open();
    *request_id = service->preview_profile(path);
    if (!*request_id)
        dialog->reject();
}

void select_application_replacement(DesktopService *const service, const app_record &record, QWidget *const parent) {
    // Копия нужна до диалога: обновление модели может инвалидировать выбранную запись.
    const auto original = record;
    const auto path = QFileDialog::getOpenFileName(
        parent, QCoreApplication::translate("Fora.Deck", "Select the replacement application"),
        QFileInfo(original.path).absolutePath());
    if (path.isEmpty())
        return;
    service->recover_paths({{original.id,
                             original.name,
                             original.path,
                             path,
                             original.working_directory,
                             original.working_directory,
                             {}}});
}

QWidget *profile_view(const ui_context &context, QWidget *const parent) {
    using namespace ui_helpers;
    auto *service = static_cast<DesktopService *>(context.service);
    auto *widget = new QWidget(parent);
    auto *layout = settings_layout(widget, QCoreApplication::translate("Fora.Deck", "Profile and diagnostics"));
    auto *diagnostics = new QPlainTextEdit;
    diagnostics->setProperty("rounded_surface", true);
    diagnostics->setReadOnly(true);
    diagnostics->setFixedHeight(appearance::scaled(*context.settings, 148));
    diagnostics->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Current profile diagnostics"));
    layout->addWidget(diagnostics);
    auto *export_button =
        button(QCoreApplication::translate("Fora.Deck", "Export safe diagnostics…"), nullptr, "export");
    layout->addWidget(export_button, 0, Qt::AlignLeft);
    layout->addWidget(label(QCoreApplication::translate(
                                "Fora.Deck", "The report includes local profile paths. Check them before sharing it."),
                            "caption"));
    settings_section(layout, QCoreApplication::translate("Fora.Deck", "Complete profile backup"));
    layout->addWidget(label(
        QCoreApplication::translate(
            "Fora.Deck", "Backups include the library, scenarios, workspaces, history and settings, including private "
                         "paths and arguments. Copy documents and plugins separately. Tokens are excluded."),
        "muted"));
    auto *backup = button(QCoreApplication::translate("Fora.Deck", "Back up profile…"), nullptr, "export");
    auto *restore = button(QCoreApplication::translate("Fora.Deck", "Restore profile…"), nullptr, "import");
    settings_actions(layout, {backup, restore});
    settings_section(layout, QCoreApplication::translate("Fora.Deck", "Recover application paths"));
    layout->addWidget(
        label(QCoreApplication::translate(
                  "Fora.Deck", "If you moved a folder, review the new application paths before applying them."),
              "muted"));
    auto *recover = button(QCoreApplication::translate("Fora.Deck", "Recover moved folder…"), nullptr, "folder");
    layout->addWidget(recover, 0, Qt::AlignLeft);
    auto *restart_hint =
        label(QCoreApplication::translate(
                  "Fora.Deck",
                  "The profile was restored. Restart Fora.Deck to apply its settings before making further changes."),
              "muted");
    layout->addWidget(restart_hint);
    layout->addStretch(1);
    const auto update = [=] {
        const auto text = service->diagnostics_text();
        if (diagnostics->toPlainText() != text)
            diagnostics->setPlainText(text);
        const bool idle = !service->profile_busy() && !service->restart_required();
        const bool replace_allowed = idle && !service->is_discovering() && !service->is_scenario_active();
        export_button->setEnabled(idle);
        backup->setEnabled(replace_allowed && service->is_ready());
        restore->setEnabled(replace_allowed);
        recover->setEnabled(replace_allowed && service->is_ready());
        restart_hint->setVisible(service->restart_required());
    };
    QObject::connect(service, &DesktopService::profile_state_changed, widget, update);
    QObject::connect(service, &DesktopService::catalog_changed, widget, update);
    QObject::connect(service, &DesktopService::discovery_changed, widget, update);
    QObject::connect(service, &DesktopService::scenario_changed, widget, [=] { update(); });
    QObject::connect(service, &DesktopService::operation_changed, widget, [=] { update(); });
    QObject::connect(backup, &QPushButton::clicked, widget, [=] {
        QFileDialog dialog(widget, QCoreApplication::translate("Fora.Deck", "Back up complete profile"));
        dialog.setAcceptMode(QFileDialog::AcceptSave);
        dialog.setNameFilter(QCoreApplication::translate("Fora.Deck", "Fora.Deck profile (*.foradeckprofile)"));
        dialog.setDefaultSuffix("foradeckprofile");
        dialog.selectFile("foradeck-" + QDateTime::currentDateTimeUtc().toString("yyyy-MM-dd") + ".foradeckprofile");
        if (dialog.exec() != QDialog::Accepted || dialog.selectedFiles().isEmpty())
            return;
        service->backup_profile(dialog.selectedFiles().first());
    });
    QObject::connect(restore, &QPushButton::clicked, widget, [=] { select_profile_restore(context, widget); });
    QObject::connect(recover, &QPushButton::clicked, widget, [=] { select_root_recovery(context, widget); });
    QObject::connect(export_button, &QPushButton::clicked, widget, [=] {
        const auto path = QFileDialog::getSaveFileName(
            widget, QCoreApplication::translate("Fora.Deck", "Export safe diagnostics"), "foradeck-diagnostics.json",
            QCoreApplication::translate("Fora.Deck", "JSON files (*.json)"));
        if (!path.isEmpty())
            service->export_diagnostics(path);
    });
    update();
    return widget;
}

void show_library_health(const ui_context &context) {
    using namespace ui_helpers;
    auto *service = static_cast<DesktopService *>(context.service);
    if (auto *existing = context.window->findChild<QDialog *>("library_health", Qt::FindDirectChildrenOnly)) {
        existing->show();
        existing->raise();
        existing->activateWindow();
        return;
    }
    auto *dialog = new QDialog(context.window);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(QCoreApplication::translate("Fora.Deck", "Library health"));
    dialog->setObjectName("library_health");
    prepare_dialog(dialog, context, {920, 640}, {640, 420});
    auto *root = new QVBoxLayout(dialog);
    auto *contents = new QWidget;
    auto *layout = new QVBoxLayout(contents);
    layout->setContentsMargins(0, 0, 0, 0);
    auto *summary = label({});
    auto *last_error = label({}, "muted");
    layout->addWidget(summary);
    layout->addWidget(last_error);
    auto *tabs = new QTabWidget;
    auto *table = new QTableWidget(0, 3);
    table->setObjectName("library_health_applications");
    table->setTabKeyNavigation(false);
    table->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    table->setHorizontalHeaderLabels({QCoreApplication::translate("Fora.Deck", "Name"),
                                      QCoreApplication::translate("Fora.Deck", "Problem"),
                                      QCoreApplication::translate("Fora.Deck", "Target")});
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->verticalHeader()->hide();
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    auto *files = new QPlainTextEdit;
    files->setReadOnly(true);
    files->setAccessibleName(QCoreApplication::translate("Fora.Deck", "File index diagnostics"));
    auto *report = new QPlainTextEdit;
    report->setReadOnly(true);
    tabs->addTab(table, QCoreApplication::translate("Fora.Deck", "Applications"));
    tabs->addTab(files, QCoreApplication::translate("Fora.Deck", "File index diagnostics"));
    tabs->addTab(report, QCoreApplication::translate("Fora.Deck", "Scan report"));
    tabs->setMinimumHeight(appearance::scaled(service->settings, 170));
    layout->addWidget(tabs, 1);
    auto *actions = new AdaptiveToolbar;
    auto *availability = action_button(context.actions.value("refresh_availability"));
    auto *locate = button(QCoreApplication::translate("Fora.Deck", "Locate application…"));
    auto *recover = button(QCoreApplication::translate("Fora.Deck", "Recover moved folder…"));
    auto *refresh_files = button(QCoreApplication::translate("Fora.Deck", "Refresh file index"));
    actions->addWidget(availability);
    actions->addWidget(locate);
    actions->addWidget(recover);
    actions->addWidget(refresh_files);
    layout->addLayout(actions);
    auto *area = scroll(contents);
    area->setFrameShape(QFrame::NoFrame);
    area->setFocusPolicy(Qt::NoFocus);
    contents->setAutoFillBackground(false);
    QObject::connect(qApp, &QApplication::focusChanged, area, [=](QWidget *, QWidget *now) {
        if (now && now->parentWidget() == contents)
            area->ensureWidgetVisible(now, 0, 4);
    });
    root->addWidget(area, 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    root->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    const auto selected_record = [=]() -> const app_record * {
        const auto selected = table->selectionModel()->selectedRows().value(0);
        return selected.isValid() ? service->model.find(selected.data(Qt::UserRole).toLongLong()) : nullptr;
    };
    const auto update_actions = [=] {
        const bool idle = service->is_ready() && !service->profile_busy() && !service->restart_required();
        const auto *record = selected_record();
        locate->setEnabled(idle && tabs->currentWidget() == table && record && !record->available &&
                           Application::file_target(*record));
        recover->setEnabled(idle && !service->is_discovering() && !service->is_scenario_active());
        refresh_files->setEnabled(idle && service->files->is_enabled());
    };
    const auto update = [=] {
        const auto *selected = selected_record();
        const auto selected_id = selected ? selected->id : 0;
        const QSignalBlocker blocker(table);
        table->setRowCount(0);
        qsizetype unavailable = 0;
        qsizetype disconnected = 0;
        qsizetype failed = 0;
        QHash<qint64, QString> reasons;
        for (const auto &candidate : service->removal_candidates())
            reasons.insert(candidate.id, candidate.removal_reason);
        for (const auto &record : service->catalog().applications) {
            unavailable += !record.available;
            disconnected += record.volume_unavailable;
            failed += service->launch_errors().contains(record.id);
            QStringList problems;
            if (!record.available)
                problems.append(record.volume_unavailable
                                    ? QCoreApplication::translate("Fora.Deck", "Drive disconnected or unavailable")
                                    : QCoreApplication::translate("Fora.Deck", "File unavailable; the entry is kept"));
            if (reasons.contains(record.id))
                problems.append(reasons.value(record.id));
            if (service->launch_errors().contains(record.id))
                problems.append(QCoreApplication::translate("Fora.Deck", "Launch failed this session: %1")
                                    .arg(service->launch_errors().value(record.id)));
            if (problems.isEmpty())
                continue;
            const auto row = table->rowCount();
            table->insertRow(row);
            const QStringList values{record.name, problems.join('\n'),
                                     QDir::toNativeSeparators(Application::application_path(record))};
            for (int column = 0; column < 3; ++column) {
                auto *item = new QTableWidgetItem(values[column]);
                item->setToolTip(values[column]);
                item->setData(Qt::UserRole, record.id);
                table->setItem(row, column, item);
            }
            if (record.id == selected_id)
                table->setCurrentCell(row, 0);
        }
        table->resizeRowsToContents();
        summary->setText(
            QCoreApplication::translate(
                "Fora.Deck",
                "Unavailable applications: %1; on unavailable drives: %2; removal candidates: %3; launch failures: %4.")
                .arg(unavailable)
                .arg(disconnected)
                .arg(reasons.size())
                .arg(failed));
        const auto error = service->last_error().user_message;
        last_error->setText(
            error.isEmpty()
                ? QCoreApplication::translate("Fora.Deck", "No operation errors recorded this session.")
                : QCoreApplication::translate("Fora.Deck", "Last operation error this session: %1").arg(error));
        files->setPlainText(service->files->diagnostics_text());
        report->setPlainText(service->discovery_report());
        update_actions();
    };
    QObject::connect(table, &QTableWidget::itemSelectionChanged, dialog, update_actions);
    QObject::connect(tabs, &QTabWidget::currentChanged, dialog, update_actions);
    QObject::connect(locate, &QPushButton::clicked, dialog, [=] {
        if (const auto *record = selected_record(); record && locate->isEnabled())
            select_application_replacement(service, *record, dialog);
    });
    QObject::connect(recover, &QPushButton::clicked, dialog, [=] { select_root_recovery(context, dialog); });
    QObject::connect(refresh_files, &QPushButton::clicked, service->files, &FileManager::rescan);
    QObject::connect(service, &DesktopService::catalog_changed, dialog, update);
    QObject::connect(service, &DesktopService::selection_changed, dialog, update);
    QObject::connect(service, &DesktopService::catalog_preview_ready, dialog, update);
    QObject::connect(service, &DesktopService::profile_state_changed, dialog, update);
    QObject::connect(service, &DesktopService::discovery_changed, dialog, update);
    QObject::connect(service, &DesktopService::operation_changed, dialog, [=] { update(); });
    QObject::connect(service, &DesktopService::application_launch_finished, dialog, [=] { update(); });
    QObject::connect(service, &DesktopService::scenario_steps_changed, dialog, update);
    QObject::connect(service, &DesktopService::discovery_report_changed, dialog, update);
    QObject::connect(service->files, &FileManager::status_changed, dialog,
                     [=] { files->setPlainText(service->files->diagnostics_text()); });
    update();
    dialog->open();
}
