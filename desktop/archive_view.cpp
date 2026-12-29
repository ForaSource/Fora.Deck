#include <atomic>
#include <limits>
#include <memory>
#include <QAbstractTableModel>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QLineEdit>
#include <QListWidget>
#include <QLocale>
#include <QMutex>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QSignalBlocker>
#include <QSortFilterProxyModel>
#include <QTableView>
#include <QtConcurrentRun>

#include "archive_view.h"
#include "ArchiveStorage.h"
#include "DesktopService.h"
#include "PathHelpers.h"
#include "photo_albums.h"
#include "PhotoAlbums.h"
#include "ProfileView.h"
#include "UiHelpers.h"

namespace {
using namespace ui_helpers;
using archive::status;
using archive::task;

QString text_for(status state) {
    switch (state) {
    case status::missing:
        return QCoreApplication::translate("Fora.Deck", "Not found in checked files");
    case status::exact:
        return QCoreApplication::translate("Fora.Deck", "Exact copy");
    case status::similar:
        return QCoreApplication::translate("Fora.Deck", "Similar picture");
    case status::edition:
        return QCoreApplication::translate("Fora.Deck", "Possible edition");
    case status::hard_link:
        return QCoreApplication::translate("Fora.Deck", "Hard link · same file");
    case status::conflict:
        return QCoreApplication::translate("Fora.Deck", "Path conflict");
    case status::unchecked:
        return QCoreApplication::translate("Fora.Deck", "Not checked");
    case status::copied:
        return QCoreApplication::translate("Fora.Deck", "Copied and verified");
    case status::planned:
        return QCoreApplication::translate("Fora.Deck", "Ready to copy");
    case status::verified:
        return QCoreApplication::translate("Fora.Deck", "Verified in backup");
    case status::damaged:
        return QCoreApplication::translate("Fora.Deck", "Changed or unreadable");
    case status::incomplete:
        return QCoreApplication::translate("Fora.Deck", "Incomplete");
    case status::excluded:
        return QCoreApplication::translate("Fora.Deck", "Not selected");
    case status::failed:
        return QCoreApplication::translate("Fora.Deck", "Copy not verified");
    }
    return {};
}

QString drive_text(archive::placement drives) {
    switch (drives) {
    case archive::placement::same_volume:
        return QCoreApplication::translate("Fora.Deck",
                                           "Same volume. These copies cannot protect against drive failure.");
    case archive::placement::same_drive:
        return QCoreApplication::translate("Fora.Deck", "Different volumes on the same physical drive.");
    case archive::placement::different_drives:
        return QCoreApplication::translate("Fora.Deck", "The system reports different physical drives.");
    case archive::placement::unknown:
        return QCoreApplication::translate("Fora.Deck", "Could not confirm whether the drives are independent.");
    }
    return {};
}

QString date_text(const QDateTime &date) {
    return QLocale().toString(date.toLocalTime(), QLocale::ShortFormat);
}

QString protection_text(const archive::check_summary &history) {
    return QCoreApplication::translate("Fora.Deck",
                                       "Verified: %1 · One known copy: %2 · Changed since copying: %3 · Unchecked: %4")
        .arg(history.verified)
        .arg(history.single)
        .arg(history.changed)
        .arg(history.unchecked);
}

struct task_details {
    QString name;
    QString purpose;
    QString source;
    QString source_hint;
    QString target;
    QString target_hint;
    QString action;
};

task_details describe(task kind) {
    const auto originals = QCoreApplication::translate("Fora.Deck", "Original folder");
    const auto backup = QCoreApplication::translate("Fora.Deck", "Backup folder");
    const auto backup_hint = QCoreApplication::translate("Fora.Deck", "Choose the folder containing Fora.Deck.json");
    switch (kind) {
    case task::compare:
        return {QCoreApplication::translate("Fora.Deck", "Compare two folders"),
                QCoreApplication::translate("Fora.Deck", "See which files already have copies and choose what to add."),
                originals,
                QCoreApplication::translate("Fora.Deck", "Where are the files you want to check?"),
                QCoreApplication::translate("Fora.Deck", "Folder with copies"),
                QCoreApplication::translate("Fora.Deck", "Where should Fora.Deck look for copies?"),
                QCoreApplication::translate("Fora.Deck", "Compare folders")};
    case task::duplicates:
        return {QCoreApplication::translate("Fora.Deck", "Find duplicates"),
                QCoreApplication::translate(
                    "Fora.Deck", "Find identical files in one folder and its subfolders. Nothing will be deleted."),
                QCoreApplication::translate("Fora.Deck", "Folder to search"),
                QCoreApplication::translate("Fora.Deck", "Choose a folder to search"),
                {},
                {},
                QCoreApplication::translate("Fora.Deck", "Find duplicates")};
    case task::backup:
        return {QCoreApplication::translate("Fora.Deck", "Create a backup"),
                QCoreApplication::translate(
                    "Fora.Deck", "Save a copy of your files to an empty folder, preferably on another drive."),
                QCoreApplication::translate("Fora.Deck", "What to back up"),
                QCoreApplication::translate("Fora.Deck", "Choose the folder with your files"),
                QCoreApplication::translate("Fora.Deck", "Where to save the backup"),
                QCoreApplication::translate("Fora.Deck", "Choose an empty folder"),
                QCoreApplication::translate("Fora.Deck", "Review files")};
    case task::verify:
        return {
            QCoreApplication::translate("Fora.Deck", "Check a backup"),
            QCoreApplication::translate("Fora.Deck", "Find missing or changed files without needing the originals."),
            backup,
            backup_hint,
            {},
            {},
            QCoreApplication::translate("Fora.Deck", "Check backup")};
    case task::restore:
        return {QCoreApplication::translate("Fora.Deck", "Restore files"),
                QCoreApplication::translate("Fora.Deck",
                                            "Choose files from a verified backup and restore them to an empty folder."),
                backup,
                backup_hint,
                QCoreApplication::translate("Fora.Deck", "Where to restore files"),
                QCoreApplication::translate("Fora.Deck", "Choose an empty folder"),
                QCoreApplication::translate("Fora.Deck", "Check files to restore")};
    case task::resume:
        return {QCoreApplication::translate("Fora.Deck", "Resume a backup"),
                QCoreApplication::translate("Fora.Deck", "Finish an interrupted backup using the original files."),
                originals,
                QCoreApplication::translate("Fora.Deck", "Choose the same folder you backed up before"),
                QCoreApplication::translate("Fora.Deck", "Incomplete backup"),
                backup_hint,
                QCoreApplication::translate("Fora.Deck", "Check remaining files")};
    }
    return {};
}

QString report_text(const archive::report &report) {
    if (!report.error.isEmpty())
        return report.error;
    if (report.cancelled)
        return QCoreApplication::translate("Fora.Deck",
                                           "Stopped. Verified before stopping: %1. Check again to continue.")
            .arg(report.count(status::copied));
    auto message = date_text(report.checked);
    if (report.operation == task::compare || report.operation == task::duplicates) {
        if (report.entries.isEmpty() && !report.partial) {
            message += " · " + (report.operation == task::duplicates
                                    ? QCoreApplication::translate("Fora.Deck", "No duplicates found.")
                                    : QCoreApplication::translate("Fora.Deck", "No files in the original folder."));
        } else {
            for (const auto state : {status::missing, status::exact, status::similar, status::edition, status::conflict,
                                     status::hard_link})
                if (const auto count = report.count(state))
                    message += " · " + text_for(state) + ": " + QString::number(count);
        }
        const auto review =
            std::find_if(report.entries.cbegin(), report.entries.cend(),
                         [](const archive::entry &item) { return item.review_album && item.can_copy(); });
        if (review != report.entries.cend())
            message += '\n' + review->reason;
    } else {
        if (!report.description.isEmpty())
            message += " · " + report.description;
        if (report.operation != task::backup) {
            const auto pending = report.operation == task::resume ? report.count(status::planned) : 0;
            message += QCoreApplication::translate("Fora.Deck", " · Missing: %1 · Changed or unreadable: %2")
                           .arg(report.count(status::incomplete) + pending)
                           .arg(report.count(status::damaged));
        }
        if (report.operation == task::verify || report.operation == task::resume)
            message += QCoreApplication::translate("Fora.Deck", " · Verified: %1").arg(report.count(status::verified));
        if (!report.transferred && archive::needs_target(report.operation))
            message +=
                QCoreApplication::translate("Fora.Deck", " · Ready to copy: %1").arg(report.count(status::planned));
        if (report.folders_only() || (report.transferred && report.entries.isEmpty()))
            message += QCoreApplication::translate("Fora.Deck", " · Empty folders: %1").arg(report.directories.size());
        if (report.selection)
            message += "\n" + QCoreApplication::translate("Fora.Deck", "This transfer covers a selection of files.");
    }
    if (report.transferred)
        message += QCoreApplication::translate("Fora.Deck", " · Copied and verified: %1 · Failed: %2")
                       .arg(report.count(status::copied))
                       .arg(report.count(status::failed));
    if (archive::needs_target(report.operation))
        message += "\n" + drive_text(report.drives);
    if (report.history.checked.isValid()) {
        if (report.history.changed || report.history.unchecked || report.previous_check.isValid())
            message += "\n" + protection_text(report.history);
        if (report.history.limited)
            message += "\n" + QCoreApplication::translate("Fora.Deck",
                                                          "Change tracking is limited to 10,000 files per folder.");
    }
    if (report.partial)
        message += "\n" + QCoreApplication::translate(
                              "Fora.Deck", "Partial check. Counts cover only the files that could be checked.");
    if (report.pictures_limited)
        message += "\n" + QCoreApplication::translate(
                              "Fora.Deck", "Visual comparison reached its limit. Some pictures were not compared.");
    return message;
}

QString size_text(qint64 bytes) {
    return bytes < 0 ? QStringLiteral("—") : QLocale().formattedDataSize(bytes);
}

QString entry_details(const archive::entry &item) {
    auto result =
        text_for(item.state) + " · " + size_text(item.original.size) + "\n" + QDir::toNativeSeparators(item.path);
    if (!item.peer.isEmpty())
        result += "\n" + QCoreApplication::translate("Fora.Deck", "Match: %1").arg(QDir::toNativeSeparators(item.peer));
    if (item.can_copy() || item.state == status::conflict || item.state == status::failed)
        result +=
            "\n" +
            QCoreApplication::translate("Fora.Deck", "Destination: %1").arg(QDir::toNativeSeparators(item.destination));
    if (item.state == status::edition || item.state == status::similar)
        result += "\n" + QCoreApplication::translate("Fora.Deck", "Review this candidate. Its contents are different.");
    if (item.single)
        result += "\n" + QCoreApplication::translate("Fora.Deck", "Only one instance was found in the two folders.");
    if (item.changed_since.isValid())
        result += "\n" + QCoreApplication::translate("Fora.Deck", "The original changed since the copy verified on %1.")
                             .arg(date_text(item.changed_since));
    if (item.new_since_check)
        result += "\n" + QCoreApplication::translate("Fora.Deck", "New path since the previous check.");
    else if (item.edited_since_check)
        result += "\n" + QCoreApplication::translate("Fora.Deck", "Contents changed since the previous check.");
    if (!item.reason.isEmpty())
        result += "\n" + item.reason;
    return result;
}

class Results final : public QAbstractTableModel {
public:
    using QAbstractTableModel::QAbstractTableModel;
    archive::report result;
    QSet<int> selected;
    bool has_photos = false;

    int rowCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : int(result.entries.size());
    }
    int columnCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : 4; }
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (role != Qt::DisplayRole || orientation != Qt::Horizontal)
            return {};
        switch (section) {
        case 0:
            return QCoreApplication::translate("Fora.Deck", "Status");
        case 1:
            return QCoreApplication::translate("Fora.Deck", "Source");
        case 2:
            return QCoreApplication::translate("Fora.Deck", "Size");
        case 3:
            return QCoreApplication::translate("Fora.Deck", "Match or destination");
        }
        return {};
    }
    QVariant data(const QModelIndex &index, int role) const override {
        if (!index.isValid())
            return {};
        const auto &item = result.entries.at(index.row());
        if (role == Qt::CheckStateRole && index.column() == 0 && result.ready() && item.can_copy())
            return selected.contains(index.row()) ? Qt::Checked : Qt::Unchecked;
        if (role == Qt::ToolTipRole)
            return entry_details(item).toHtmlEscaped().replace('\n', "<br>");
        if (role == Qt::UserRole)
            return int(item.state);
        if (role != Qt::DisplayRole)
            return {};
        switch (index.column()) {
        case 0:
            return item.changed_since.isValid() ? QCoreApplication::translate("Fora.Deck", "Changed since copying")
                                                : text_for(item.state);
        case 1:
            return QDir::toNativeSeparators(item.relative);
        case 2:
            return size_text(item.original.size);
        case 3:
            return QDir::toNativeSeparators(item.peer.isEmpty() ? item.destination : item.peer);
        }
        return {};
    }
    Qt::ItemFlags flags(const QModelIndex &index) const override {
        auto flags = QAbstractTableModel::flags(index);
        if (index.isValid() && index.column() == 0 && result.ready() && result.entries.at(index.row()).can_copy())
            flags |= Qt::ItemIsUserCheckable;
        return flags;
    }
    bool setData(const QModelIndex &index, const QVariant &value, int role) override {
        if (role != Qt::CheckStateRole || !(flags(index) & Qt::ItemIsUserCheckable))
            return false;
        if (value.toInt() == Qt::Checked)
            selected.insert(index.row());
        else
            selected.remove(index.row());
        emit dataChanged(index, index, {role});
        return true;
    }
    void replace(archive::report next) {
        beginResetModel();
        result = std::move(next);
        has_photos =
            result.ready() && result.operation == task::compare &&
            std::any_of(result.entries.cbegin(), result.entries.cend(), [](const auto &item) {
                return item.original.valid() && item.state != status::unchecked && photo_albums::media_file(item.path);
            });
        select_missing(true, false);
        endResetModel();
    }
    void select_missing(bool checked, bool update = true) {
        selected.clear();
        if (checked && result.ready())
            for (int i = 0; i < rowCount(); ++i)
                if (const auto &item = result.entries.at(i);
                    (item.state == status::missing || item.state == status::planned) && item.can_copy() &&
                    !item.review_album)
                    selected.insert(i);
        if (update && rowCount())
            emit dataChanged(index(0, 0), index(rowCount() - 1, 0), {Qt::CheckStateRole});
    }
    QString selected_size() const {
        qint64 bytes = 0;
        for (const int row : selected) {
            const auto size = result.entries.at(row).original.size;
            if (size > std::numeric_limits<qint64>::max() - bytes)
                return QCoreApplication::translate("Fora.Deck", "Unknown size");
            bytes += size;
        }
        return size_text(bytes);
    }
};

class StatusFilter final : public QSortFilterProxyModel {
    int selected = all;

protected:
    bool filterAcceptsRow(int row, const QModelIndex &) const override {
        const auto &item = static_cast<Results *>(sourceModel())->result.entries.at(row);
        return selected == all || selected == int(item.state) || (selected == single && item.single) ||
               (selected == changed && item.changed_since.isValid()) ||
               (selected == updates && (item.new_since_check || item.edited_since_check));
    }

public:
    enum { all = -1, single = -2, changed = -3, updates = -4 };
    void choose(int state) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
        beginFilterChange();
#endif
        selected = state;
#if QT_VERSION >= QT_VERSION_CHECK(6, 10, 0)
        endFilterChange(Direction::Rows);
#else
        invalidateFilter();
#endif
    }
};

ui_context context_for(DesktopService &service, QWidget *owner) {
    ui_context context;
    context.service = &service;
    context.settings = &service.settings;
    context.window = owner->window();
    return context;
}

void show_pictures(DesktopService &service, QWidget *owner, const archive::entry &item) {
    auto *dialog = new QDialog(owner);
    dialog->setObjectName("archive_pictures");
    dialog->setWindowTitle(QCoreApplication::translate("Fora.Deck", "Compare pictures"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    prepare_dialog(dialog, context_for(service, owner), {1060, 640});
    auto *layout = new QGridLayout(dialog);
    for (int side = 0; side < 2; ++side) {
        const auto path = side ? item.peer : item.path;
        auto *title = label(side ? QCoreApplication::translate("Fora.Deck", "Archive candidate")
                                 : QCoreApplication::translate("Fora.Deck", "Original"),
                            "subheading");
        layout->addWidget(title, 0, side);
        auto *image = label(QCoreApplication::translate("Fora.Deck", "Loading…"));
        image->setAlignment(Qt::AlignCenter);
        auto *area = scroll(image);
        layout->addWidget(area, 1, side);
        auto *name = label(QFileInfo(path).fileName(), "muted");
        name->setToolTip(QDir::toNativeSeparators(path).toHtmlEscaped());
        name->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        name->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        layout->addWidget(name, 2, side);
        auto *watcher = new QFutureWatcher<QImage>(dialog);
        QObject::connect(watcher, &QFutureWatcher<QImage>::finished, dialog, [watcher, image] {
            const auto decoded = watcher->result();
            if (decoded.isNull()) {
                image->setText(QCoreApplication::translate("Fora.Deck", "Image unavailable or changed. Check again."));
                return;
            }
            image->setPixmap(QPixmap::fromImage(decoded));
        });
        watcher->setFuture(QtConcurrent::run([item, side] { return archive::preview(item, side != 0, 720); }));
    }
    layout->setRowStretch(1, 1);
    auto *close = button(QCoreApplication::translate("Fora.Deck", "Close"));
    QObject::connect(close, &QPushButton::clicked, dialog, &QDialog::accept);
    layout->addWidget(close, 3, 0, 1, 2, Qt::AlignRight);
    dialog->open();
}

struct job_state {
    std::atomic_bool cancelled{false};
    QMutex mutex;
    QString current;
    qint64 bytes = 0;
};

class ArchiveView final : public QWidget {
    DesktopService &service;
    QWidget *tasks = new QWidget;
    QWidget *form = new QWidget;
    QVBoxLayout *column = new QVBoxLayout(form);
    QList<QBoxLayout *> task_rows;
    QHash<task, QPushButton *> choices;
    task current = task::compare;
    QPushButton *back;
    QWidget *inputs = new QWidget;
    QPushButton *adjust;
    QPushButton *recheck;
    QLabel *heading;
    QLabel *purpose;
    QLabel *read_scope;
    QLabel *next_step;
    QPushButton *remember;
    QPushButton *resume;
    QString last_original;
    QString last_backup;
    QString last_comparison;
    QComboBox *source;
    QLineEdit *target;
    QLabel *source_title;
    QLineEdit *description;
    QLabel *target_title;
    QPushButton *source_picker;
    QPushButton *target_picker;
    QPushButton *preferences;
    QPushButton *review_updates;
    QCheckBox *consent;
    QCheckBox *pictures;
    QPushButton *check;
    QPushButton *cancel;
    QPushButton *details;
    QProgressBar *progress;
    QLabel *summary;
    QComboBox *filter;
    QTableView *table;
    QPlainTextEdit *selected_item;
    QPushButton *copy;
    QPushButton *select;
    QPushButton *clear;
    QPushButton *compare_pictures;
    QPushButton *find_albums;
    archive::folder album_source;
    archive::folder album_target;
    QPushButton *relocate;
    QPushButton *relocate_files;
    QFutureWatcher<archive::report> worker;
    QFutureWatcher<bool> availability;
    QFutureWatcher<archive::folder> discovery;
    archive::reminder discovering;
    archive::folder offered;
    bool was_offline = false;
    bool show_updates = false;
    QTimer ticker;
    QTimer check_drives;
    std::shared_ptr<job_state> active;
    Results results;
    StatusFilter filtered;

    task operation() const { return current; }
    QString source_path() const { return QDir::fromNativeSeparators(source->currentText()); }
    QString target_path() const { return QDir::fromNativeSeparators(target->text()); }
    int selected_row() const { return filtered.mapToSource(table->currentIndex()).row(); }

    void reset() {
        show_updates = false;
        adjust->setChecked(false);
        if (operation() != task::compare || source_path() != album_source.path || target_path() != album_target.path) {
            album_source = {};
            album_target = {};
        }
        const QSignalBlocker blocked(consent);
        consent->setChecked(false);
        results.replace({});
        QString note;
        if (operation() == task::compare &&
            normalized_path(target_path()) == normalized_path(archive::reference_folder(service.settings))) {
            const auto prior = archive::last_check(service.settings, source_path());
            if (prior.checked.isValid())
                note =
                    QCoreApplication::translate("Fora.Deck", "Last check on %1. Current files have not been checked.")
                        .arg(date_text(prior.checked)) +
                    " " + protection_text(prior);
        }
        summary->setText(note);
        selected_item->clear();
        filter->clear();
        sync_controls();
    }

    void sync_controls() {
        const bool with_target = archive::needs_target(operation());
        const bool comparing = operation() == task::compare;
        const bool idle = !active && !service.profile_busy() && !service.restart_required();
        back->setEnabled(!active);
        source->setEnabled(idle);
        source_picker->setEnabled(idle);
        preferences->setEnabled(idle);
        review_updates->setVisible(offered.valid());
        review_updates->setEnabled(idle);
        target->setVisible(with_target);
        target->setEnabled(idle);
        target_title->setVisible(with_target);
        target_picker->setVisible(with_target);
        target_picker->setEnabled(idle);
        description->setVisible(operation() == task::backup);
        description->setEnabled(idle && !results.result.transferred);
        consent->setEnabled(idle);
        pictures->setVisible(comparing);
        pictures->setEnabled(idle);
        QString hint;
        if (!idle)
            hint = service.restart_required()
                       ? QCoreApplication::translate("Fora.Deck", "Restart Fora.Deck to continue.")
                       : QCoreApplication::translate("Fora.Deck", "Wait for the current operation to finish.");
        else if (source_path().trimmed().isEmpty() || (with_target && target_path().trimmed().isEmpty())) {
            const auto field = source_path().trimmed().isEmpty() ? source_title : target_title;
            hint = QCoreApplication::translate("Fora.Deck", "Use Browse to fill in “%1”.").arg(field->text());
        } else if (with_target && normalized_path(source_path()) == normalized_path(target_path()))
            hint = QCoreApplication::translate("Fora.Deck", "Choose two different folders.");
        else if (!consent->isChecked())
            hint = QCoreApplication::translate("Fora.Deck", "Allow reading to start the check.");
        next_step->setText(hint);
        next_step->setVisible(!active && !hint.isEmpty());
        check->setEnabled(hint.isEmpty());
        check->setVisible(!active);
        cancel->setVisible(bool(active));
        progress->setVisible(bool(active));
        const auto &report = results.result;
        const bool ready = !active && report.ready();
        inputs->setVisible(!active && (!ready || adjust->isChecked()));
        adjust->setVisible(ready);
        recheck->setVisible(ready && !adjust->isChecked());
        recheck->setEnabled(check->isEnabled());
        purpose->setVisible(!ready);
        summary->setVisible(active || !summary->text().isEmpty());
        remember->setVisible(ready && comparing && !saved_pair());
        remember->setEnabled(idle && !service.settings.property("profile_locked").toBool());
        const bool missing = ready && (operation() == task::verify || operation() == task::restore) &&
                             (report.count(status::incomplete) || report.recreate_folders);
        const bool interrupted = operation() == task::backup && !report.manifest_digest.isEmpty() &&
                                 (report.cancelled || !report.error.isEmpty() || report.count(status::failed));
        resume->setVisible(!active && (report.existing_backup || missing || interrupted));
        resume->setEnabled(idle);
        const bool actions = with_target && !active && report.ready() &&
                             std::any_of(report.entries.cbegin(), report.entries.cend(),
                                         [](const archive::entry &item) { return item.can_copy(); });
        const bool populated = !active && report.ready() && !report.entries.isEmpty();
        filter->setVisible(populated);
        table->setVisible(populated);
        column->setStretch(column->count() - 1, populated ? 0 : 1);
        selected_item->setVisible(populated);
        details->setVisible(!active && !report.warnings.isEmpty());
        const bool folders_only = !active && report.ready() && report.folders_only();
        const bool transfer =
            report.operation == task::verify ||
            (report.transferred && (report.operation == task::backup || report.operation == task::restore ||
                                    report.operation == task::resume));
        const bool can_recover = populated && transfer && consent->isChecked() &&
                                 (report.count(status::copied) || report.count(status::verified));
        relocate->setVisible(can_recover);
        relocate->setEnabled(idle);
        relocate_files->setVisible(can_recover && !service.files->saved_path_keys().isEmpty());
        relocate_files->setEnabled(idle && !service.settings.property("profile_locked").toBool());
        select->setVisible(actions);
        select->setText(comparing ? QCoreApplication::translate("Fora.Deck", "Select missing")
                                  : QCoreApplication::translate("Fora.Deck", "Select ready files"));
        clear->setVisible(actions);
        find_albums->setVisible(populated && results.has_photos);
        find_albums->setEnabled(idle && consent->isChecked());
        copy->setVisible(actions || folders_only);
        copy->setEnabled(idle && consent->isChecked() && (folders_only || !results.selected.isEmpty()));
        if (folders_only)
            copy->setText(QCoreApplication::translate("Fora.Deck", "Copy folder structure"));
        else {
            const auto wording = operation() == task::restore
                                     ? QCoreApplication::translate("Fora.Deck", "Restore selected (%1 · %2)")
                                     : QCoreApplication::translate("Fora.Deck", "Copy selected (%1 · %2)");
            copy->setText(wording.arg(results.selected.size()).arg(results.selected_size()));
        }
        update_selection();
    }

    void update_selection() {
        const int row = selected_row();
        if (row < 0 || row >= results.rowCount()) {
            selected_item->clear();
            compare_pictures->hide();
            return;
        }
        const auto &item = results.result.entries.at(row);
        selected_item->setPlainText(entry_details(item));
        compare_pictures->setVisible(!active && item.state == status::similar && results.result.ready());
    }

    void build_tasks();
    void open_task(task kind);
    void all_tasks();
    bool saved_pair() const;
    void folders_saved(bool remember_pair);
    void edit_folders(bool remember_pair = false);
    void resizeEvent(QResizeEvent *event) override {
        QWidget::resizeEvent(event);
        const auto direction =
            width() >= appearance::scaled(service.settings, 760) ? QBoxLayout::LeftToRight : QBoxLayout::TopToBottom;
        for (auto *row : task_rows)
            row->setDirection(direction);
    }
    void look_for_reference();
    void review_reference();
    void confirm_copy();
    void begin_check();
    void completed();
    void update_availability();
    void run(std::function<archive::report(const archive::control &)> work) {
        active = std::make_shared<job_state>();
        ticker.start();
        cancel->setEnabled(true);
        summary->setText(QCoreApplication::translate("Fora.Deck", "Checking folders…"));
        sync_controls();
        worker.setFuture(QtConcurrent::run([state = active, work = std::move(work)] {
            archive::control job{[state] { return state->cancelled.load(); },
                                 [state](const QString &file, qint64 bytes) {
                                     QMutexLocker lock(&state->mutex);
                                     state->current = file;
                                     state->bytes = bytes;
                                 }};
            return work(job);
        }));
    }

public:
    explicit ArchiveView(DesktopService &service, QWidget *parent);
    ~ArchiveView() override {
        if (active)
            active->cancelled = true;
    }
};

void ArchiveView::build_tasks() {
    auto *layout = new QVBoxLayout(tasks);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(10);
    auto *title = new AdaptiveToolbar;
    title->addWidget(label(QCoreApplication::translate("Fora.Deck", "What would you like to do?"), "heading"), 1);
    preferences = button(QCoreApplication::translate("Fora.Deck", "Folder protection"), "quiet", "lock");
    preferences->setObjectName("archive_preferences");
    title->addWidget(preferences);
    layout->addLayout(title);

    const auto row = [&] {
        auto *line = new QBoxLayout(QBoxLayout::TopToBottom);
        line->setSpacing(10);
        layout->addLayout(line);
        task_rows.append(line);
    };
    const auto add = [&](task kind, const QString &id, const QString &icon) {
        const auto info = describe(kind);
        auto *choice = button({});
        choice->setObjectName("archive_task_" + id);
        choice->setAccessibleName(info.name);
        choice->setAccessibleDescription(info.purpose);
        choice->setCursor(Qt::PointingHandCursor);
        choice->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Minimum);
        auto *line = new QHBoxLayout(choice);
        line->setContentsMargins(16, 14, 14, 14);
        line->setSpacing(12);
        line->addWidget(icon_badge(icon, appearance::scaled(service.settings, 40)));
        auto *text = new QVBoxLayout;
        text->setSpacing(4);
        text->addWidget(label(info.name, "subheading"));
        text->addWidget(label(info.purpose, "muted"));
        line->addLayout(text, 1);
        auto *arrow = new QLabel;
        const int size = appearance::scaled(service.settings, 18);
        arrow->setProperty("accent_icon", "chevron_right");
        arrow->setPixmap(appearance::icon("chevron_right", palette().color(QPalette::Link)).pixmap(size, size));
        line->addWidget(arrow);
        for (auto *part : choice->findChildren<QLabel *>())
            part->setAttribute(Qt::WA_TransparentForMouseEvents);
        task_rows.last()->addWidget(choice, 1);
        choices.insert(kind, choice);
        connect(choice, &QPushButton::clicked, this, [this, kind] { open_task(kind); });
    };
    layout->addWidget(label(QCoreApplication::translate("Fora.Deck", "Ordinary folders"), "muted"));
    row();
    add(task::compare, "compare", "folder");
    add(task::duplicates, "duplicates", "search");
    layout->addSpacing(8);
    layout->addWidget(label(QCoreApplication::translate("Fora.Deck", "Fora.Deck backups"), "muted"));
    row();
    add(task::backup, "backup", "save");
    add(task::verify, "verify", "scan");
    row();
    add(task::restore, "restore", "undo");
    add(task::resume, "resume", "play");
    layout->addStretch(1);
}

void ArchiveView::all_tasks() {
    if (active)
        return;
    if (operation() == task::verify || operation() == task::restore)
        last_backup = source_path();
    else {
        last_original = source_path();
        if (operation() == task::compare)
            last_comparison = target_path();
        if (operation() == task::resume || (operation() == task::backup && (results.result.existing_backup ||
                                                                            !results.result.manifest_digest.isEmpty())))
            last_backup = target_path();
    }
    reset();
    form->hide();
    tasks->show();
    choices.value(operation())->setFocus(Qt::BacktabFocusReason);
}

void ArchiveView::open_task(task kind) {
    if (active)
        return;
    description->clear();
    current = kind;
    const auto info = describe(kind);
    heading->setText(info.name);
    purpose->setText(info.purpose);
    check->setText(info.action);
    source_title->setText(info.source);
    source->setAccessibleName(info.source);
    source_picker->setAccessibleName(info.source);
    source->lineEdit()->setPlaceholderText(info.source_hint);
    target_title->setText(info.target);
    target->setAccessibleName(info.target);
    target_picker->setAccessibleName(info.target);
    target->setPlaceholderText(info.target_hint);
    const bool from_backup = kind == task::verify || kind == task::restore;
    const QSignalBlocker first(source);
    const QSignalBlocker second(target);
    source->clear();
    if (!from_backup)
        for (const auto &path : archive::important_folders(service.settings))
            source->addItem(QDir::toNativeSeparators(path));
    if (from_backup || !last_original.isEmpty() || kind != task::compare)
        source->setEditText(QDir::toNativeSeparators(from_backup ? last_backup : last_original));
    if (kind == task::compare)
        target->setText(QDir::toNativeSeparators(last_comparison.isEmpty() ? archive::reference_folder(service.settings)
                                                                           : last_comparison));
    else if (kind == task::resume)
        target->setText(QDir::toNativeSeparators(last_backup));
    else
        target->clear();
    read_scope->setText(
        from_backup ? QCoreApplication::translate(
                          "Fora.Deck", "Only files listed in the backup will be checked. Nothing will be replaced.")
        : kind == task::resume
            ? QCoreApplication::translate(
                  "Fora.Deck",
                  "Only missing files with unchanged originals can be added. Existing files stay in place.")
            : QCoreApplication::translate(
                  "Fora.Deck",
                  "The check includes hidden files. ZIP and other archives stay closed. No files will be changed."));
    reset();
    tasks->hide();
    form->show();
    source->setFocus(Qt::TabFocusReason);
}

bool ArchiveView::saved_pair() const {
    const auto paths = archive::important_folders(service.settings);
    return archive::storage::same_location(archive::reference_location(service.settings), results.result.target) &&
           std::any_of(paths.cbegin(), paths.cend(), [this](const auto &path) {
               return normalized_path(path) == normalized_path(results.result.source.path);
           });
}

void ArchiveView::folders_saved(bool remember_pair) {
    if (!remember_pair) {
        last_original.clear();
        last_comparison.clear();
    } else if (results.result.ready() && saved_pair()) {
        archive::remember_check(service.settings, results.result);
        service.notify(QCoreApplication::translate("Fora.Deck", "Folders saved. Cleanup will skip both folders."));
    }
    sync_controls();
}

void ArchiveView::edit_folders(bool remember_pair) {
    auto *dialog = new QDialog(this);
    dialog->setObjectName("archive_folders");
    dialog->setWindowTitle(QCoreApplication::translate("Fora.Deck", "Folder protection"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    prepare_dialog(dialog, context_for(service, this), {720, 550}, {400, 320});
    auto *layout = new QVBoxLayout(dialog);
    auto *page = new QWidget;
    auto *contents = new QVBoxLayout(page);
    contents->addWidget(label(QCoreApplication::translate(
        "Fora.Deck",
        "Fora.Deck skips all folders listed here during cleanup. You decide when to check or copy files.")));
    const auto section = [&](const QString &title, QWidget *control, QPushButton *action, QPushButton *remove) {
        contents->addSpacing(4);
        auto *divider = new QFrame;
        divider->setObjectName("settings_divider");
        divider->setFixedHeight(1);
        contents->addWidget(divider);
        auto *header = new AdaptiveToolbar;
        auto *caption = label(title, "subheading");
        caption->setBuddy(control);
        control->setAccessibleName(title);
        header->addWidget(caption, 1);
        header->addWidget(action);
        header->addWidget(remove);
        contents->addLayout(header);
    };
    const auto list = [&](const QString &title, const QStringList &folders, const QString &name, const QString &hint) {
        auto *items = new QListWidget;
        items->setObjectName(name);
        items->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        items->setTextElideMode(Qt::ElideMiddle);
        auto *add = button(QCoreApplication::translate("Fora.Deck", "Add folder…"), "quiet", "folder");
        auto *remove = button(QCoreApplication::translate("Fora.Deck", "Remove from list"), "quiet");
        add->setObjectName(name + "_add");
        remove->setObjectName(name + "_remove");
        add->setAccessibleDescription(title);
        remove->setAccessibleDescription(title);
        section(title, items, add, remove);
        auto *empty = label(hint, "muted");
        empty->setObjectName(name + "_empty");
        contents->addWidget(empty);
        contents->addWidget(items);
        const auto append = [items](const QString &path) {
            if (path.isEmpty())
                return;
            for (int i = 0; i < items->count(); ++i)
                if (normalized_path(items->item(i)->text()) == normalized_path(path))
                    return;
            auto *item = new QListWidgetItem(QDir::toNativeSeparators(path), items);
            item->setToolTip(item->text().toHtmlEscaped());
        };
        for (const auto &path : folders)
            append(path);
        const auto refresh_list = [=] {
            const int count = items->count();
            empty->setVisible(!count);
            remove->setVisible(count > 0);
            items->setVisible(count > 0);
            if (count)
                items->setFixedHeight(qMin(count, 3) * items->sizeHintForRow(0) + 2 * items->frameWidth());
        };
        refresh_list();
        // The layout is destroyed before the controls. The list model also resets during teardown.
        connect(items->model(), &QAbstractItemModel::rowsInserted, contents, refresh_list);
        connect(items->model(), &QAbstractItemModel::rowsRemoved, contents, refresh_list);
        connect(items->model(), &QAbstractItemModel::modelReset, contents, refresh_list);
        remove->setEnabled(false);
        connect(items, &QListWidget::currentRowChanged, remove, [remove](int row) { remove->setEnabled(row >= 0); });
        connect(add, &QPushButton::clicked, dialog, [=] { append(QFileDialog::getExistingDirectory(dialog, title)); });
        connect(remove, &QPushButton::clicked, dialog, [=] { delete items->takeItem(items->currentRow()); });
        return items;
    };
    const auto originals = archive::important_folders(service.settings);
    auto *important =
        list(QCoreApplication::translate("Fora.Deck", "Original folders"),
             remember_pair ? QStringList{source_path()} + originals : originals, "archive_important",
             QCoreApplication::translate("Fora.Deck", "Add folders you compare regularly, such as Pictures."));
    if (remember_pair && important->count())
        important->setCurrentRow(0);
    contents->addWidget(label(
        QCoreApplication::translate("Fora.Deck", "After comparison with the folder below, this device keeps the last "
                                                 "result and checksums for each original folder."),
        "muted"));

    const auto previous = archive::reference_location(service.settings);
    const auto remembered = std::make_shared<archive::folder>(remember_pair ? results.result.target : previous);
    auto *reference = new QLineEdit;
    reference->setReadOnly(true);
    reference->setObjectName("archive_reference");
    auto *choose = button({}, "quiet", "folder");
    auto *forget = button(QCoreApplication::translate("Fora.Deck", "Unlink folder"), "quiet");
    choose->setObjectName("archive_choose_reference");
    forget->setObjectName("archive_forget_reference");
    section(QCoreApplication::translate("Fora.Deck", "Folder with copies"), reference, choose, forget);
    auto *reference_hint =
        label(QCoreApplication::translate("Fora.Deck", "Choose a folder to use by default when comparing originals."),
              "muted");
    contents->addWidget(reference_hint);
    contents->addWidget(reference);
    auto *reminder = new QCheckBox(QCoreApplication::translate("Fora.Deck", "Remind me when the drive reconnects"));
    reminder->setObjectName("archive_reconnect");
    contents->addWidget(reminder);
    auto *reminder_hint = label({}, "muted");
    contents->addWidget(reminder_hint);
    auto *excluded = list(QCoreApplication::translate("Fora.Deck", "Skip during cleanup only"),
                          service.settings.value("archive/excluded").toStringList(), "archive_exclusions",
                          QCoreApplication::translate("Fora.Deck", "Add folders to protect without tracking checks."));
    contents->addStretch();
    layout->addWidget(ui_helpers::scroll(page), 1);
    auto *warning = label({});
    warning->setObjectName("archive_history_warning");
    warning->setProperty("status_kind", "warning");
    layout->addWidget(warning);
    auto *error = label({});
    error->setProperty("status_kind", "warning");
    error->hide();
    layout->addWidget(error);
    const auto collect = [](QListWidget *items) {
        QStringList folders;
        for (int i = 0; i < items->count(); ++i)
            folders.append(QDir::fromNativeSeparators(items->item(i)->text()));
        return folders;
    };
    const auto update_warning = [=] {
        if (!previous.path.isEmpty() && !archive::storage::same_location(previous, *remembered)) {
            warning->setText(QCoreApplication::translate(
                "Fora.Deck", "Saving will unlink the previous folder with copies and clear check history for all "
                             "originals. Files will stay in place."));
            warning->show();
            return;
        }
        const auto current = collect(important);
        const bool removed = std::any_of(originals.cbegin(), originals.cend(), [&](const QString &path) {
            return !current.contains(path, path_case_sensitivity);
        });
        warning->setText(QCoreApplication::translate(
            "Fora.Deck", "Saving clears the check history of removed folders. Files will stay in place."));
        warning->setVisible(removed);
    };
    connect(important->model(), &QAbstractItemModel::rowsInserted, contents, update_warning);
    connect(important->model(), &QAbstractItemModel::rowsRemoved, contents, update_warning);
    connect(important->model(), &QAbstractItemModel::modelReset, contents, update_warning);
    const bool remind = archive::reconnect_reminder(service.settings).enabled();
    const auto refresh = [=] {
        const bool chosen = !remembered->path.isEmpty();
        const bool reliable = archive::supports_reminders(*remembered);
        reference->setText(QDir::toNativeSeparators(remembered->path));
        reference->setVisible(chosen);
        reference_hint->setVisible(!chosen);
        choose->setText(chosen ? QCoreApplication::translate("Fora.Deck", "Change folder…")
                               : QCoreApplication::translate("Fora.Deck", "Choose folder…"));
        forget->setVisible(chosen);
        reminder->setVisible(reliable);
        reminder->setEnabled(reliable);
        reminder->setChecked(remind && archive::storage::same_location(previous, *remembered));
        reminder_hint->setVisible(chosen);
        reminder_hint->setText(
            reliable
                ? QCoreApplication::translate("Fora.Deck", "While running, Fora.Deck checks only the drive and folder "
                                                           "IDs for this reminder.")
                : QCoreApplication::translate("Fora.Deck", "This drive cannot be identified reliably. Select the "
                                                           "folder manually after reconnecting."));
        error->hide();
        update_warning();
    };
    refresh();
    connect(choose, &QPushButton::clicked, dialog, [=] {
        const auto location = QFileDialog::getExistingDirectory(dialog, reference->accessibleName());
        if (location.isEmpty())
            return;
        const auto selected = archive::inspect_folder(location);
        if (!selected.valid()) {
            error->setText(
                QCoreApplication::translate("Fora.Deck", "Choose an accessible local folder without links."));
            error->show();
            return;
        }
        *remembered = selected;
        refresh();
    });
    connect(forget, &QPushButton::clicked, dialog, [=] {
        *remembered = {};
        refresh();
    });
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Save)->setText(QCoreApplication::translate("Fora.Deck", "Save"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QCoreApplication::translate("Fora.Deck", "Cancel"));
    buttons->button(QDialogButtonBox::Save)->setProperty("primary", true);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, dialog, [=, this, checked = results.result.checked] {
        if (service.profile_busy() || service.restart_required())
            return;
        const auto &report = results.result;
        if (remember_pair && (!report.ready() || report.checked != checked || !archive::available(report.source) ||
                              !archive::available(report.target))) {
            error->setText(QCoreApplication::translate(
                "Fora.Deck",
                "One of the checked folders is no longer available. Close this window and compare the folders again."));
            error->show();
            return;
        }
        const auto saved = archive::storage::save_protection(service.settings, collect(important), *remembered,
                                                             collect(excluded), reminder->isChecked());
        if (saved == archive::storage::save_result::unavailable) {
            error->setText(
                QCoreApplication::translate("Fora.Deck", "Connect the drive with copies or turn off the reminder."));
            error->show();
            return;
        }
        if (saved != archive::storage::save_result::saved) {
            error->setText(QCoreApplication::translate("Fora.Deck", "Cannot save protected folders."));
            error->show();
            return;
        }
        offered = {};
        was_offline = false;
        folders_saved(remember_pair);
        dialog->accept();
        look_for_reference();
    });
    dialog->open();
}

void ArchiveView::look_for_reference() {
    if (active || discovery.isRunning() || service.profile_busy() || service.restart_required())
        return;
    discovering = archive::reconnect_reminder(service.settings);
    if (discovering.enabled())
        discovery.setFuture(QtConcurrent::run([request = discovering] { return archive::find_reference(request); }));
}

void ArchiveView::review_reference() {
    if (!offered.valid() || active)
        return;
    auto *dialog = new QDialog(this);
    dialog->setObjectName("archive_reconnect_review");
    dialog->setProperty("foradeckPluginProtected", true);
    dialog->setWindowTitle(QCoreApplication::translate("Fora.Deck", "Check the reconnected drive"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    prepare_dialog(dialog, context_for(service, this), {680, 380}, {400, 280});
    auto *layout = new QVBoxLayout(dialog);
    const auto previous = archive::reference_folder(service.settings);
    if (normalized_path(previous) != normalized_path(offered.path))
        layout->addWidget(label(
            QCoreApplication::translate("Fora.Deck", "Previous folder: %1").arg(QDir::toNativeSeparators(previous)),
            "muted"));
    layout->addWidget(label(QCoreApplication::translate("Fora.Deck", "Folder with copies: %1")
                                .arg(QDir::toNativeSeparators(offered.path))));
    auto *originals = new QComboBox;
    originals->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    originals->setMinimumContentsLength(8);
    originals->setEditable(true);
    for (const auto &path : archive::important_folders(service.settings))
        originals->addItem(QDir::toNativeSeparators(path));
    if (!source_path().isEmpty() && operation() == task::compare)
        originals->setEditText(source->currentText());
    field(layout, QCoreApplication::translate("Fora.Deck", "Original folder"), originals);
    layout->addWidget(label(
        QCoreApplication::translate("Fora.Deck", "Confirm the folder and start a new check to see changes since the "
                                                 "last comparison. Nothing will be copied or deleted automatically."),
        "muted"));
    layout->addStretch();
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Cancel)->setText(QCoreApplication::translate("Fora.Deck", "Cancel"));
    auto *choose =
        buttons->addButton(QCoreApplication::translate("Fora.Deck", "Use this location"), QDialogButtonBox::AcceptRole);
    choose->setProperty("primary", true);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, dialog, [this, dialog, originals, location = offered] {
        if (active || service.profile_busy() || service.restart_required() || offered != location ||
            !archive::accept_reference(service.settings, location)) {
            service.notify(QCoreApplication::translate("Fora.Deck", "The folder with copies is no longer available."));
            dialog->reject();
            return;
        }
        service.settings.sync();
        open_task(task::compare);
        offered = {};
        source->setEditText(originals->currentText());
        target->setText(QDir::toNativeSeparators(location.path));
        reset();
        show_updates = true;
        dialog->accept();
    });
    dialog->open();
}

void ArchiveView::begin_check() {
    const auto a = source_path();
    const auto b = target_path();
    const auto kind = operation();
    const bool similarities = pictures->isChecked();
    const auto reference = archive::reference_location(service.settings);
    const auto history = archive::last_check(service.settings, a);
    results.replace({});
    run([a, b, kind, similarities, reference, history, original = album_source,
         album = album_target](const archive::control &job) {
        const auto resolve = [&](const QString &path) {
            return normalized_path(path) == normalized_path(reference.path) ? reference : archive::inspect_folder(path);
        };
        const auto first = original.valid() && a == original.path ? original : resolve(a);
        switch (kind) {
        case task::duplicates:
            return archive::duplicates(first, job);
        case task::backup:
            return archive::plan_backup(first, resolve(b), job);
        case task::verify:
            return archive::verify_backup(first, job);
        case task::restore:
            return archive::plan_restore(first, resolve(b), job);
        case task::resume:
            return archive::plan_resume(first, resolve(b), job);
        case task::compare: {
            const bool selected_album = album.valid() && b == album.path && original.valid() && a == original.path;
            const auto destination = selected_album ? album : resolve(b);
            // Keep the first comparison in memory in case the user saves this pair after reviewing it.
            auto tracking = history;
            if (!archive::storage::same_location(tracking.target, destination)) {
                tracking = {};
                tracking.target = destination;
            }
            return archive::compare(first, destination, similarities, job, tracking, selected_album);
        }
        }
        return archive::report{};
    });
}

void ArchiveView::confirm_copy() {
    if (!copy->isEnabled() || !results.result.ready())
        return;
    auto *dialog = new QDialog(this);
    dialog->setObjectName("confirm_archive_copy");
    dialog->setProperty("foradeckPluginProtected", true);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(QCoreApplication::translate("Fora.Deck", "Confirm file copy"));
    prepare_dialog(dialog, context_for(service, this), {860, 540});
    auto *outer = new QVBoxLayout(dialog);
    auto *contents = new QWidget;
    auto *layout = new QVBoxLayout(contents);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(label(QCoreApplication::translate("Fora.Deck", "New files: %1 · %2")
                                .arg(results.selected.size())
                                .arg(results.selected_size()),
                            "subheading"));
    auto *review = new QTableView;
    auto *preview = new Results(review);
    archive::report chosen;
    for (int i = 0; i < results.rowCount(); ++i) {
        if (!results.selected.contains(i))
            continue;
        auto item = results.result.entries.at(i);
        item.relative = item.path;
        item.peer.clear();
        chosen.entries.append(std::move(item));
    }
    if (results.result.folders_only()) {
        const auto restore = operation() == task::restore;
        const QDir from(restore ? QDir(results.result.source.path).filePath("Files") : results.result.source.path);
        const QDir to(restore ? results.result.target.path : QDir(results.result.target.path).filePath("Files"));
        for (const auto &name : QStringList{QString{}} + results.result.directories) {
            archive::entry item;
            item.relative = item.path = QDir::cleanPath(from.filePath(name));
            item.destination = QDir::cleanPath(to.filePath(name));
            item.state = status::planned;
            chosen.entries.append(std::move(item));
        }
    }
    preview->replace(std::move(chosen));
    review->setModel(preview);
    review->setTabKeyNavigation(false);
    review->setMinimumHeight(appearance::scaled(service.settings, 128));
    review->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Selected file paths"));
    review->setEditTriggers(QAbstractItemView::NoEditTriggers);
    review->setSelectionBehavior(QAbstractItemView::SelectRows);
    review->setSelectionMode(QAbstractItemView::SingleSelection);
    review->setTextElideMode(Qt::ElideMiddle);
    review->setWordWrap(false);
    review->verticalHeader()->hide();
    review->hideColumn(0);
    review->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    review->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    review->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
    layout->addWidget(review, 1);
    auto *paths = new QPlainTextEdit;
    paths->setReadOnly(true);
    paths->setTabChangesFocus(true);
    paths->setObjectName("archive_confirmation_paths");
    paths->setAccessibleName(review->accessibleName());
    paths->setFixedHeight(appearance::scaled(service.settings, 82));
    layout->addWidget(paths);
    connect(review->selectionModel(), &QItemSelectionModel::currentChanged, dialog,
            [preview, paths](const QModelIndex &index) {
                if (!index.isValid())
                    return;
                const auto &item = preview->result.entries.at(index.row());
                paths->setPlainText(QDir::toNativeSeparators(item.path) + "\n→ " +
                                    QDir::toNativeSeparators(item.destination));
            });
    auto note =
        QCoreApplication::translate("Fora.Deck", "Only the listed files will be copied. Originals stay in place. "
                                                 "Existing files are never replaced. Each new copy will be read back.");
    if (operation() == task::backup) {
        results.result.description = description->text().trimmed();
        note +=
            "\n" + QCoreApplication::translate("Fora.Deck", "Fora.Deck.json will store the description, relative paths "
                                                            "and checksums. File contents will be placed in Files.");
        note +=
            "\n" + QCoreApplication::translate("Fora.Deck", "Backup description: %1")
                       .arg(results.result.description.isEmpty() ? QStringLiteral("—") : results.result.description);
    }
    auto *warning = label(note);
    warning->setTextFormat(Qt::PlainText);
    warning->setObjectName("archive_confirmation_note");
    layout->insertWidget(1, warning);
    if (operation() != task::compare) {
        auto destination = QCoreApplication::translate("Fora.Deck", "Destination: %1")
                               .arg(QDir::toNativeSeparators(results.result.target.path));
        if (operation() == task::resume || results.selected.size() == results.rowCount())
            destination +=
                QCoreApplication::translate("Fora.Deck", " · Folders: %1").arg(results.result.directories.size());
        auto *target_path = new QLineEdit(destination);
        target_path->setObjectName("archive_confirmation_destination");
        target_path->setReadOnly(true);
        target_path->setAccessibleName(destination);
        target_path->setCursorPosition(0);
        layout->addWidget(target_path);
    }
    outer->addWidget(ui_helpers::scroll(contents), 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Cancel)->setText(QCoreApplication::translate("Fora.Deck", "Cancel"));
    auto *approve =
        buttons->addButton(QCoreApplication::translate("Fora.Deck", "Copy files"), QDialogButtonBox::AcceptRole);
    approve->setProperty("primary", true);
    approve->setAutoDefault(false);
    buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
    outer->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, dialog,
            [this, dialog, when = results.result.checked, rows = results.selected] {
                dialog->accept();
                if (results.result.checked != when || !copy->isEnabled() || results.selected != rows)
                    return;
                run([plan = results.result, rows](const archive::control &job) {
                    return archive::copy_selected(plan, rows, job);
                });
            });
    dialog->open();
    review->selectRow(0);
}

void ArchiveView::completed() {
    ticker.stop();
    active.reset();
    adjust->setChecked(false);
    results.replace(worker.result());
    const auto &report = results.result;
    if (report.operation == task::duplicates)
        service.files->remember_duplicates(report);
    filter->clear();
    filter->addItem(QCoreApplication::translate("Fora.Deck", "All results (%1)").arg(results.rowCount()), -1);
    for (const auto state : {status::missing, status::similar, status::edition, status::exact, status::hard_link,
                             status::conflict, status::unchecked, status::copied, status::failed, status::planned,
                             status::verified, status::damaged, status::incomplete, status::excluded})
        if (const auto count = report.count(state))
            filter->addItem(text_for(state) + " (" + QString::number(count) + ")", int(state));
    if (report.ready() && report.history.checked.isValid()) {
        archive::remember_check(service.settings, report);
        if (report.history.single)
            filter->addItem(QCoreApplication::translate("Fora.Deck", "One known copy (%1)").arg(report.history.single),
                            StatusFilter::single);
        if (report.history.changed)
            filter->addItem(
                QCoreApplication::translate("Fora.Deck", "Changed since copying (%1)").arg(report.history.changed),
                StatusFilter::changed);
        const auto updated = std::count_if(report.entries.cbegin(), report.entries.cend(), [](const auto &item) {
            return item.new_since_check || item.edited_since_check;
        });
        if (updated) {
            filter->addItem(QCoreApplication::translate("Fora.Deck", "New or edited since %1 (%2)")
                                .arg(date_text(report.previous_check))
                                .arg(updated),
                            StatusFilter::updates);
            if (show_updates) {
                results.selected.removeIf([&](int row) {
                    const auto &item = report.entries.at(row);
                    return !item.new_since_check && !item.edited_since_check;
                });
                filter->setCurrentIndex(filter->findData(StatusFilter::updates));
            }
        }
    }
    show_updates = false;
    summary->setText(report_text(report));
    if (results.rowCount())
        table->selectRow(0);
    sync_controls();
}

void ArchiveView::update_availability() {
    const auto &plan = results.result;
    if (active || availability.isRunning() || !plan.ready() || !isVisible())
        return;
    availability.setProperty("checked", plan.checked);
    availability.setFuture(QtConcurrent::run([first = plan.source, second = plan.target, kind = plan.operation] {
        return archive::available(first) && (!archive::needs_target(kind) || archive::available(second));
    }));
}

ArchiveView::ArchiveView(DesktopService &service, QWidget *parent) : QWidget(parent), service(service) {
    auto *outer = new QVBoxLayout(this);
    outer->setContentsMargins(2, 4, 2, 8);
    review_updates = button(QCoreApplication::translate("Fora.Deck", "Drive reconnected · Review changes…"));
    review_updates->setObjectName("archive_review_updates");
    outer->addWidget(review_updates, 0, Qt::AlignLeft);
    build_tasks();
    outer->addWidget(tasks, 1);
    outer->addWidget(form, 1);
    form->hide();
    auto *layout = column;
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(8);
    auto *header = new AdaptiveToolbar;
    back = button(QCoreApplication::translate("Fora.Deck", "All tasks"), "quiet", "chevron_left");
    back->setObjectName("archive_back");
    header->addWidget(back);
    heading = label({}, "subheading");
    header->addWidget(heading, 1);
    adjust = button(QCoreApplication::translate("Fora.Deck", "Folders and options"), "quiet", "settings");
    adjust->setObjectName("archive_options");
    adjust->setCheckable(true);
    header->addWidget(adjust);
    recheck = button(QCoreApplication::translate("Fora.Deck", "Check again"), "quiet", "refresh");
    recheck->setObjectName("archive_recheck");
    header->addWidget(recheck);
    layout->addLayout(header);
    auto *setup = new QVBoxLayout(inputs);
    setup->setContentsMargins(0, 0, 0, 0);
    setup->setSpacing(8);
    layout->addWidget(inputs);
    purpose = label({});
    setup->addWidget(purpose);

    auto *locations = new QGridLayout;
    locations->setVerticalSpacing(6);
    source_title = label({}, "muted");
    source = new QComboBox;
    source->setEditable(true);
    source->setInsertPolicy(QComboBox::NoInsert);
    source->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    source->setMinimumContentsLength(6);
    source->setObjectName("archive_source");
    source_title->setBuddy(source);
    source_picker = button(QCoreApplication::translate("Fora.Deck", "Browse…"), nullptr, "folder");
    locations->addWidget(source_title, 0, 0, 1, 2);
    locations->addWidget(source, 1, 0);
    locations->addWidget(source_picker, 1, 1);
    target_title = label({}, "muted");
    target = new QLineEdit;
    target->setObjectName("archive_target");
    target_title->setBuddy(target);
    target_picker = button(QCoreApplication::translate("Fora.Deck", "Browse…"), nullptr, "folder");
    locations->addWidget(target_title, 2, 0, 1, 2);
    locations->addWidget(target, 3, 0);
    locations->addWidget(target_picker, 3, 1);
    locations->setColumnStretch(0, 1);
    setup->addLayout(locations);

    description = new QLineEdit;
    description->setObjectName("archive_description");
    description->setMaxLength(256);
    description->setPlaceholderText(
        QCoreApplication::translate("Fora.Deck", "Optional description saved with the files"));
    description->setAccessibleName(description->placeholderText());
    setup->addWidget(description);

    pictures = new QCheckBox(QCoreApplication::translate("Fora.Deck", "Compare pictures visually"));
    pictures->setObjectName("archive_pictures_option");
    pictures->setChecked(true);
    setup->addWidget(pictures);
    read_scope = label({}, "muted");
    setup->addWidget(read_scope);
    consent = new QCheckBox(QCoreApplication::translate("Fora.Deck", "Read files for this check"));
    consent->setObjectName("archive_consent");
    consent->setProperty("foradeckPluginProtected", true);
    setup->addWidget(consent);
    auto *options = new AdaptiveToolbar;
    check = button({}, "primary");
    check->setObjectName("archive_check");
    cancel = button(QCoreApplication::translate("Fora.Deck", "Stop"));
    cancel->setObjectName("archive_stop");
    options->addWidget(check);
    next_step = label({}, "muted");
    next_step->setObjectName("archive_next_step");
    options->addWidget(next_step, 1);
    setup->addLayout(options);
    layout->addWidget(cancel, 0, Qt::AlignLeft);
    summary = label({}, "muted");
    summary->setObjectName("archive_summary");
    summary->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    layout->addWidget(summary);
    resume = button(QCoreApplication::translate("Fora.Deck", "Resume this backup"), nullptr, "play");
    resume->setObjectName("archive_resume_offer");
    layout->addWidget(resume, 0, Qt::AlignLeft);
    progress = new QProgressBar;
    progress->setRange(0, 0);
    progress->setTextVisible(false);
    progress->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Checking files"));
    layout->addWidget(progress);

    auto *commands = new AdaptiveToolbar;
    filter = new QComboBox;
    filter->setObjectName("archive_filter");
    filter->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Filter by status"));
    filter->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    commands->addWidget(filter);
    details = button(QCoreApplication::translate("Fora.Deck", "Skipped paths…"), "quiet");
    commands->addWidget(details);
    select = button(QCoreApplication::translate("Fora.Deck", "Select missing"), "quiet");
    clear = button(QCoreApplication::translate("Fora.Deck", "Clear selection"), "quiet");
    commands->addWidget(select);
    commands->addWidget(clear);
    layout->addLayout(commands);

    filtered.setSourceModel(&results);
    table = new QTableView;
    table->setObjectName("archive_results");
    table->setTabKeyNavigation(false);
    table->setAccessibleName(QCoreApplication::translate("Fora.Deck", "File comparison"));
    table->setModel(&filtered);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setTextElideMode(Qt::ElideMiddle);
    table->setWordWrap(false);
    table->setShowGrid(false);
    table->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
    table->setMinimumHeight(appearance::scaled(service.settings, 128));
    table->verticalHeader()->hide();
    table->verticalHeader()->setDefaultSectionSize(appearance::scaled(service.settings, 36));
    auto *columns = table->horizontalHeader();
    columns->setSectionResizeMode(QHeaderView::Interactive);
    columns->resizeSection(0, appearance::scaled(service.settings, 264));
    columns->resizeSection(1, appearance::scaled(service.settings, 174));
    columns->resizeSection(2, appearance::scaled(service.settings, 98));
    columns->resizeSection(3, appearance::scaled(service.settings, 205));
    columns->setStretchLastSection(true);
    layout->addWidget(table, 1);
    selected_item = new QPlainTextEdit;
    selected_item->setReadOnly(true);
    selected_item->setTabChangesFocus(true);
    selected_item->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Selected file details"));
    selected_item->setFixedHeight(appearance::scaled(service.settings, 92));
    layout->addWidget(selected_item);
    auto *actions = new AdaptiveToolbar;
    copy = button({}, "primary", "copy");
    copy->setObjectName("archive_copy");
    actions->addWidget(copy);
    compare_pictures = button(QCoreApplication::translate("Fora.Deck", "Compare pictures…"));
    compare_pictures->setObjectName("archive_compare_pictures");
    actions->addWidget(compare_pictures);
    find_albums = button(QCoreApplication::translate("Fora.Deck", "Find albums and dates…"));
    find_albums->setObjectName("archive_find_albums");
    actions->addWidget(find_albums);
    relocate = button(QCoreApplication::translate("Fora.Deck", "Review application paths…"));
    relocate->setObjectName("archive_relocate");
    actions->addWidget(relocate);
    relocate_files = button(QCoreApplication::translate("Fora.Deck", "Review My files links…"));
    relocate_files->setObjectName("archive_relocate_files");
    actions->addWidget(relocate_files);
    remember = button(QCoreApplication::translate("Fora.Deck", "Remember these folders…"), "quiet", "lock");
    remember->setObjectName("archive_remember");
    actions->addWidget(remember);
    layout->addLayout(actions);
    layout->addStretch();

    connect(preferences, &QPushButton::clicked, this, [this] { edit_folders(); });
    connect(remember, &QPushButton::clicked, this, [this] { edit_folders(true); });
    connect(resume, &QPushButton::clicked, this, [this] {
        const bool from_backup = operation() == task::verify || operation() == task::restore;
        last_backup = from_backup ? source_path() : target_path();
        last_original = from_backup ? QString{} : source_path();
        open_task(task::resume);
    });
    connect(back, &QPushButton::clicked, this, &ArchiveView::all_tasks);
    connect(adjust, &QPushButton::clicked, this, &ArchiveView::sync_controls);
    connect(recheck, &QPushButton::clicked, check, &QPushButton::click);
    connect(review_updates, &QPushButton::clicked, this, &ArchiveView::review_reference);
    connect(source, &QComboBox::currentTextChanged, this, &ArchiveView::reset);
    connect(target, &QLineEdit::textChanged, this, &ArchiveView::reset);
    connect(source_picker, &QPushButton::clicked, this, [this] {
        const auto path = QFileDialog::getExistingDirectory(this, source_picker->accessibleName());
        if (!path.isEmpty())
            source->setEditText(QDir::toNativeSeparators(path));
    });
    connect(target_picker, &QPushButton::clicked, this, [this] {
        const auto path = QFileDialog::getExistingDirectory(this, target_picker->accessibleName());
        if (!path.isEmpty())
            target->setText(QDir::toNativeSeparators(path));
    });
    connect(pictures, &QCheckBox::toggled, this, &ArchiveView::reset);
    connect(consent, &QCheckBox::toggled, this, [this](bool checked) {
        if (checked)
            sync_controls();
        else
            reset();
    });
    connect(check, &QPushButton::clicked, this, &ArchiveView::begin_check);
    connect(cancel, &QPushButton::clicked, this, [this] {
        if (active)
            active->cancelled = true;
        cancel->setEnabled(false);
    });
    connect(&worker, &QFutureWatcher<archive::report>::finished, this, &ArchiveView::completed);
    connect(&ticker, &QTimer::timeout, this, [this] {
        if (!active)
            return;
        QMutexLocker lock(&active->mutex);
        const auto name = summary->fontMetrics().elidedText(QDir::toNativeSeparators(active->current), Qt::ElideMiddle,
                                                            qMax(40, summary->width() - 150));
        summary->setText(name + (active->bytes > 0 ? " · " + size_text(active->bytes) : QString()));
    });
    ticker.setInterval(150);
    connect(&check_drives, &QTimer::timeout, this, &ArchiveView::update_availability);
    check_drives.start(3000);
    auto *reconnect = new QTimer(this);
    reconnect->setInterval(10000);
    connect(reconnect, &QTimer::timeout, this, &ArchiveView::look_for_reference);
    connect(&discovery, &QFutureWatcher<archive::folder>::finished, this, [this] {
        if (archive::reconnect_reminder(this->service.settings) != discovering)
            return;
        const auto candidate = discovery.result();
        if (!candidate.valid()) {
            was_offline = true;
            offered = {};
        } else if (was_offline || candidate != discovering.reference) {
            if (offered != candidate && !isVisible())
                this->service.notify(QCoreApplication::translate(
                    "Fora.Deck", "Drive reconnected. Open Backup and restore to check for changes."));
            offered = candidate;
            was_offline = false;
        }
        sync_controls();
    });
    reconnect->start();
    QTimer::singleShot(0, this, &ArchiveView::look_for_reference);
    connect(&availability, &QFutureWatcher<bool>::finished, this, [this] {
        if (active || !results.result.ready() ||
            results.result.checked != availability.property("checked").toDateTime() || availability.result())
            return;
        reset();
        summary->setText(QCoreApplication::translate("Fora.Deck", "Not checked. Reconnect the drive and check again."));
        summary->show();
    });
    connect(filter, &QComboBox::currentIndexChanged, this, [this] {
        const int state = filter->currentData().toInt();
        filtered.choose(filter->count() ? state : StatusFilter::all);
        if (filtered.rowCount())
            table->selectRow(0);
        update_selection();
    });
    connect(table->selectionModel(), &QItemSelectionModel::currentChanged, this, &ArchiveView::update_selection);
    connect(&results, &QAbstractTableModel::dataChanged, this, &ArchiveView::sync_controls);
    connect(&service, &DesktopService::profile_state_changed, this, &ArchiveView::sync_controls);
    connect(service.files, &FileManager::saved_paths_changed, this, &ArchiveView::sync_controls);
    connect(clear, &QPushButton::clicked, this, [this] { results.select_missing(false); });
    connect(select, &QPushButton::clicked, this, [this] { results.select_missing(true); });
    connect(copy, &QPushButton::clicked, this, &ArchiveView::confirm_copy);
    connect(find_albums, &QPushButton::clicked, this, [this] {
        choose_photo_album(
            this->service, this, results.result,
            [this, checked = results.result.checked](const archive::folder &original, const archive::folder &album) {
                if (active || !results.result.ready() || results.result.checked != checked)
                    return;
                source->setEditText(QDir::toNativeSeparators(original.path));
                target->setText(QDir::toNativeSeparators(album.path));
                album_source = original;
                album_target = album;
                reset();
                summary->setText(QCoreApplication::translate(
                    "Fora.Deck",
                    "Album selected for this comparison only. Confirm the folders and check again before copying."));
                summary->show();
            });
    });
    connect(relocate, &QPushButton::clicked, this,
            [this] { preview_transferred_paths(context_for(this->service, this), this, results.result); });
    connect(relocate_files, &QPushButton::clicked, this, [this] {
        preview_transferred_paths(context_for(this->service, this), this, results.result, transfer_links::saved_files);
    });
    connect(compare_pictures, &QPushButton::clicked, this, [this] {
        const int row = selected_row();
        if (row >= 0 && results.result.ready())
            show_pictures(this->service, this, results.result.entries.at(row));
    });
    connect(details, &QPushButton::clicked, this, [this] {
        auto *dialog = new QDialog(this);
        dialog->setWindowTitle(QCoreApplication::translate("Fora.Deck", "Skipped paths"));
        prepare_dialog(dialog, context_for(this->service, this), {700, 500});
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        auto *layout = new QVBoxLayout(dialog);
        layout->addWidget(label(QCoreApplication::translate(
            "Fora.Deck", "Examples of paths that could not be checked. These may include links, unreadable files, "
                         "nested drives or a folder exceeding the scan limit.")));
        auto *list = new QPlainTextEdit(results.result.warnings.join('\n'));
        list->setReadOnly(true);
        layout->addWidget(list, 1);
        auto *close = button(QCoreApplication::translate("Fora.Deck", "Close"));
        connect(close, &QPushButton::clicked, dialog, &QDialog::accept);
        layout->addWidget(close, 0, Qt::AlignRight);
        dialog->open();
    });
    sync_controls();
}
}

QWidget *archive_view(DesktopService &service, QWidget *parent) {
    auto *contents = new ArchiveView(service, parent);
    auto *area = ui_helpers::scroll(contents);
    area->setParent(parent);
    return area;
}
