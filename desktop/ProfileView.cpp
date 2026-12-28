#include <algorithm>
#include <memory>
#include <optional>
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
#include <QMap>
#include <QPlainTextEdit>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QTabWidget>

#include "ArchiveStorage.h"
#include "Database.h"
#include "DesktopService.h"
#include "PathHelpers.h"
#include "ProfileSettings.h"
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
        if (it.key() == "desktop_scenario" || it.key() == "desktop_scenario_step")
            continue;
        bool displayed = false;
        for (const auto &entity : entities)
            displayed = displayed || entity.first == it.key();
        if (!displayed)
            lines.append(it.key() + ": " + QString::number(it.value()));
    }
    return lines.join('\n');
}

QTableWidget *recovery_table(const ui_context &context, const QStringList &columns, int width) {
    auto *table = new QTableWidget(0, static_cast<int>(columns.size()));
    table->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Path recovery preview"));
    table->setHorizontalHeaderLabels(columns);
    table->setTabKeyNavigation(false);
    table->setMinimumHeight(appearance::scaled(*context.settings, 112));
    table->verticalHeader()->setDefaultSectionSize(appearance::scaled(*context.settings, 36));
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setWordWrap(false);
    table->setTextElideMode(Qt::ElideMiddle);
    table->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    auto *header = table->horizontalHeader();
    header->setSectionResizeMode(QHeaderView::Interactive);
    const int base_width = appearance::scaled(*context.settings, width);
    for (int column = 0; column < table->columnCount(); ++column)
        header->resizeSection(column, qMax(base_width, header->sectionSizeHint(column)));
    header->setStretchLastSection(true);
    table->verticalHeader()->hide();
    return table;
}

struct recovery_actions {
    QDialogButtonBox *buttons;
    QPushButton *apply;
};

recovery_actions recovery_buttons(QDialog *dialog, QVBoxLayout *layout) {
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Cancel)->setText(QCoreApplication::translate("Fora.Deck", "Cancel"));
    auto *apply =
        buttons->addButton(QCoreApplication::translate("Fora.Deck", "Apply selected"), QDialogButtonBox::AcceptRole);
    apply->setProperty("primary", true);
    apply->setEnabled(false);
    layout->addWidget(buttons);
    apply->setAutoDefault(false);
    buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    return {buttons, apply};
}

bool settings_available(QSettings &settings) {
    return settings.status() == QSettings::NoError ||
           (settings.status() == QSettings::AccessError && profile_settings::sync(settings));
}

bool can_recover(DesktopService *service) {
    return service->is_ready() && !service->profile_busy() && !service->restart_required() &&
           !service->is_discovering() && !service->is_scenario_active() &&
           !service->settings.property("profile_locked").toBool() && settings_available(service->settings);
}

void select_root_recovery(const ui_context &context, QWidget *const parent, QString old_root = {},
                          QString new_root = {}, const std::function<bool(const path_relocation &)> &transferred = {},
                          const std::optional<path_relocation> &single = {}) {
    auto *service = static_cast<DesktopService *>(context.service);
    if (!single) {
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
    }

    auto *dialog = new QDialog(parent);
    if (transferred)
        dialog->setObjectName("archive_path_recovery");
    dialog->setProperty("foradeckPluginProtected", true);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(QCoreApplication::translate("Fora.Deck", "Preview path recovery"));
    prepare_dialog(dialog, context, {1040, 600}, {640, 400});
    auto *layout = new QVBoxLayout(dialog);
    auto *instructions = label(QCoreApplication::translate(
        "Fora.Deck", "Select the valid replacements to apply. Arguments, tags, favorites and history are preserved."));
    layout->addWidget(instructions);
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
    auto *table = recovery_table(context,
                                 {QCoreApplication::translate("Fora.Deck", "Application"),
                                  QCoreApplication::translate("Fora.Deck", "Previous path"),
                                  QCoreApplication::translate("Fora.Deck", "Replacement path"),
                                  QCoreApplication::translate("Fora.Deck", "Previous working directory"),
                                  QCoreApplication::translate("Fora.Deck", "Replacement working directory"),
                                  QCoreApplication::translate("Fora.Deck", "Status")},
                                 160);
    layout->addWidget(table, 1);
    const auto [buttons, apply] = recovery_buttons(dialog, layout);
    const auto request_id = std::make_shared<quint64>(0);
    const auto changes = std::make_shared<QVector<path_relocation>>();
    const auto update = [=] {
        qsizetype selected = 0;
        for (int row = 0; row < table->rowCount(); ++row)
            if (table->item(row, 0)->checkState() == Qt::Checked && changes->at(row).issue.isEmpty())
                ++selected;
        apply->setEnabled(selected > 0 && can_recover(service));
        if (!changes->isEmpty())
            status->setText(QCoreApplication::translate("Fora.Deck", "Selected replacements: %1 of %2")
                                .arg(selected)
                                .arg(changes->size()));
    };
    const auto populate = [=](const QVector<path_relocation> &result) {
        const QSignalBlocker blocker(table);
        *changes = result;
        if (std::ranges::any_of(result, [](const auto &change) { return change.merged_application_id != 0; }))
            instructions->setText(QCoreApplication::translate(
                "Fora.Deck", "Review the merges before selecting them. Workspaces, scenarios and shortcuts use "
                             "the remaining ID. Update external --launch-id links that use the removed ID."));
        table->setRowCount(static_cast<int>(result.size()));
        for (int row = 0; row < table->rowCount(); ++row) {
            const auto &change = result.at(row);
            QString outcome = change.issue;
            if (outcome.isEmpty()) {
                if (change.merged_application_id)
                    outcome = QCoreApplication::translate("Fora.Deck", "Merge #%1 and #%2 into #%3")
                                  .arg(change.application_id)
                                  .arg(change.existing_application_id)
                                  .arg(change.merged_application_id);
                else if (change.existing_application_id)
                    outcome = QCoreApplication::translate("Fora.Deck", "Keep both cards #%1 and #%2")
                                  .arg(change.application_id)
                                  .arg(change.existing_application_id);
                else
                    outcome = QCoreApplication::translate("Fora.Deck", "Ready");
            }
            const auto merge = change.merged_application_id ? QStringLiteral("#%1 + #%2 → #%3")
                                                                  .arg(change.application_id)
                                                                  .arg(change.existing_application_id)
                                                                  .arg(change.merged_application_id)
                                                            : QString{};
            if (!merge.isEmpty())
                table->setColumnWidth(0, qMax(table->columnWidth(0), table->fontMetrics().horizontalAdvance(merge) +
                                                                         appearance::scaled(*context.settings, 64)));
            const QStringList values{merge.isEmpty() ? change.name : merge + " · " + change.name,
                                     QDir::toNativeSeparators(change.old_path),
                                     QDir::toNativeSeparators(change.new_path),
                                     QDir::toNativeSeparators(change.old_directory),
                                     QDir::toNativeSeparators(change.new_directory),
                                     outcome};
            for (int column = 0; column < values.size(); ++column) {
                auto *item = new QTableWidgetItem(values.at(column));
                item->setToolTip(values.at(column).toHtmlEscaped());
                if (column == 0) {
                    const bool select = change.issue.isEmpty() && !transferred && !change.uses_existing_configuration;
                    item->setCheckState(select ? Qt::Checked : Qt::Unchecked);
                    if (!change.issue.isEmpty())
                        item->setFlags(item->flags() & ~Qt::ItemIsUserCheckable);
                }
                table->setItem(row, column, item);
            }
        }
        status->setText(QCoreApplication::translate("Fora.Deck", "No applications match this folder."));
        update();
    };
    if (single)
        populate({*single});
    else
        QObject::connect(service, &DesktopService::paths_preview_ready, dialog,
                         [=](const quint64 id, const QVector<path_relocation> &result) {
                             if (id == *request_id)
                                 populate(result);
                         });
    QObject::connect(table, &QTableWidget::itemChanged, dialog, update);
    QObject::connect(service, &DesktopService::profile_state_changed, dialog, update);
    QObject::connect(service, &DesktopService::discovery_changed, dialog, update);
    QObject::connect(service, &DesktopService::scenario_changed, dialog, [=] { update(); });
    QObject::connect(service, &DesktopService::operation_changed, dialog, [=](const operation_result &result) {
        if (*request_id && result.id == *request_id &&
            (result.state == operation_state::error || result.state == operation_state::cancelled))
            dialog->reject();
    });
    QObject::connect(buttons, &QDialogButtonBox::accepted, dialog, [=] {
        QVector<path_relocation> selected;
        for (int row = 0; row < table->rowCount(); ++row)
            if (table->item(row, 0)->checkState() == Qt::Checked && changes->at(row).issue.isEmpty())
                selected.append(changes->at(row));
        if (selected.isEmpty() || !can_recover(service))
            return;
        if (service->recover_paths(selected, transferred))
            dialog->accept();
    });
    dialog->open();
    if (single)
        return;
    *request_id = service->preview_paths(old_root, new_root, transferred);
    if (!*request_id)
        dialog->reject();
}

void select_saved_recovery(const ui_context &context, QWidget *parent, const QString &original,
                           const QString &destination, const QHash<QString, archive::revision> &checked,
                           const std::function<bool(const QString &)> &verified) {
    auto *service = static_cast<DesktopService *>(context.service);
    auto *dialog = new QDialog(parent);
    dialog->setObjectName("archive_saved_recovery");
    dialog->setProperty("foradeckPluginProtected", true);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(QCoreApplication::translate("Fora.Deck", "Update links in My files"));
    prepare_dialog(dialog, context, {920, 540}, {480, 340});
    auto *outer = new QVBoxLayout(dialog);
    auto *contents = new QWidget;
    auto *layout = new QVBoxLayout(contents);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(label(QCoreApplication::translate(
        "Fora.Deck", "Choose checked copies for My files. Originals and search permissions stay unchanged. "
                     "Existing tags and favorites on the copies take priority.")));
    auto *previous = new QLineEdit(QDir::toNativeSeparators(original));
    previous->setObjectName("archive_previous_folder");
    field(layout, QCoreApplication::translate("Fora.Deck", "Previous absolute folder path:"), previous);
    auto *status = label({}, "muted");
    layout->addWidget(status);
    auto *table = recovery_table(context,
                                 {QCoreApplication::translate("Fora.Deck", "Previous path"),
                                  QCoreApplication::translate("Fora.Deck", "Replacement path")},
                                 360);
    layout->addWidget(table, 1);
    outer->addWidget(scroll(contents), 1);
    const auto [buttons, apply] = recovery_buttons(dialog, outer);
    const auto update = [=] {
        int selected = 0;
        for (int row = 0; row < table->rowCount(); ++row)
            if (table->item(row, 0)->checkState() == Qt::Checked)
                ++selected;
        apply->setEnabled(selected && can_recover(service));
        if (table->rowCount())
            status->setText(QCoreApplication::translate("Fora.Deck", "Selected replacements: %1 of %2")
                                .arg(selected)
                                .arg(table->rowCount()));
    };
    const auto refresh = [=] {
        // The original drive may no longer be present. Match saved keys lexically within the old root.
        const QSignalBlocker blocker(table);
        table->setRowCount(0);
        apply->setEnabled(false);
        auto prefix = normalized_path(previous->text());
        if (!QDir::isAbsolutePath(prefix)) {
            status->setText(QCoreApplication::translate("Fora.Deck", "Enter an absolute path to the previous folder."));
            return;
        }
        if (!prefix.endsWith('/'))
            prefix += '/';
        const auto &saved = service->files->saved_path_keys();
        const QDir folder(destination);
        QMap<QString, QString> matches;
        for (const auto &path : saved) {
            if (!path.startsWith(prefix))
                continue;
            const auto relative = path.mid(prefix.size());
            if (!archive::storage::safe_relative(relative))
                continue;
            const auto target = folder.filePath(relative);
            const auto key = normalized_path(target);
            if (checked.contains(key) && !saved.contains(key))
                matches.insert(path, target);
        }
        status->setText(QCoreApplication::translate(
            "Fora.Deck",
            "No links to update. Check the previous folder path. Copies already in My files are skipped."));
        table->setRowCount(static_cast<int>(matches.size()));
        int row = 0;
        for (auto it = matches.cbegin(); it != matches.cend(); ++it, ++row) {
            for (int column = 0; column < 2; ++column) {
                const auto &path = column ? it.value() : it.key();
                auto *item = new QTableWidgetItem(QDir::toNativeSeparators(path));
                item->setData(Qt::UserRole, path);
                item->setToolTip(item->text().toHtmlEscaped());
                if (!column)
                    item->setCheckState(Qt::Unchecked);
                table->setItem(row, column, item);
            }
        }
        update();
    };
    QObject::connect(previous, &QLineEdit::textChanged, dialog, refresh);
    QObject::connect(service->files, &FileManager::saved_paths_changed, dialog, refresh);
    QObject::connect(table, &QTableWidget::itemChanged, dialog, update);
    QObject::connect(service, &DesktopService::profile_state_changed, dialog, update);
    QObject::connect(service, &DesktopService::discovery_changed, dialog, update);
    QObject::connect(service, &DesktopService::scenario_changed, dialog, update);
    QObject::connect(service, &DesktopService::catalog_changed, dialog, update);
    QObject::connect(buttons, &QDialogButtonBox::accepted, dialog, [=] {
        if (!apply->isEnabled() || !can_recover(service))
            return;
        QHash<QString, QString> links;
        for (int row = 0; row < table->rowCount(); ++row)
            if (table->item(row, 0)->checkState() == Qt::Checked)
                links.insert(table->item(row, 0)->data(Qt::UserRole).toString(),
                             table->item(row, 1)->data(Qt::UserRole).toString());
        if (links.isEmpty())
            return;
        service->files->replace_saved_paths(std::move(links), verified, service, [service](file_save_result result) {
            if (!result.error.isEmpty())
                service->notify(result.error);
            else if (settings_available(service->settings))
                service->notify(
                    QCoreApplication::translate("Fora.Deck", "Links updated in My files: %1").arg(result.added.size()));
        });
        dialog->accept();
    });
    refresh();
    dialog->open();
}
}

void preview_transferred_paths(const ui_context &context, QWidget *parent, const archive::report &transfer,
                               transfer_links links) {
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
    // Both workers recheck the selected destination inside the transaction.
    const auto verified = [root, checked](const QString &path) {
        const auto expected = checked.constFind(normalized_path(path));
        return expected != checked.cend() && expected->valid() && archive::available(root) &&
               archive::storage::inspect_file(path) == *expected && FileManager::content_volume(path) == root.volume;
    };
    if (links == transfer_links::saved_files) {
        select_saved_recovery(context, parent, original, destination, checked, verified);
        return;
    }
    select_root_recovery(context, parent, original, destination, [root, verified](const path_relocation &change) {
        if (!verified(change.new_path))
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
    // A model refresh during the file dialog may invalidate the selected record.
    const auto original = record;
    const auto path = QFileDialog::getOpenFileName(
        parent, QCoreApplication::translate("Fora.Deck", "Select the replacement application"),
        QFileInfo(original.path).absolutePath());
    if (path.isEmpty())
        return;
    path_relocation change{
        original.id, original.name, original.path, path, original.working_directory, original.working_directory, {}};
    Database::preview_relocation_merge(service->catalog(), change);
    if (!change.issue.isEmpty()) {
        service->notify(change.issue);
        return;
    }
    if (!change.uses_existing_configuration) {
        service->recover_paths({change});
        return;
    }
    ui_context context;
    context.service = service;
    context.settings = &service->settings;
    context.window = parent;
    select_root_recovery(context, parent, {}, {}, {}, change);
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
        QCoreApplication::translate("Fora.Deck",
                                    "Backups include the library, workspaces, history and settings, including private "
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
    auto *empty = label(QCoreApplication::translate("Fora.Deck", "No application issues to display."), "muted");
    empty->setAlignment(Qt::AlignCenter);
    empty->setAttribute(Qt::WA_TransparentForMouseEvents);
    auto *empty_layout = new QVBoxLayout(table->viewport());
    empty_layout->addWidget(empty);
    auto *files = new QPlainTextEdit;
    files->setReadOnly(true);
    files->setAccessibleName(QCoreApplication::translate("Fora.Deck", "File index diagnostics"));
    auto *report = new QPlainTextEdit;
    report->setReadOnly(true);
    report->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Scan report"));
    report->setPlaceholderText(QCoreApplication::translate("Fora.Deck", "Scan results will appear here."));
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
        empty->setVisible(service->is_ready() && table->rowCount() == 0);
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
