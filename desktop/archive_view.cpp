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

QString explanation(task operation) {
    switch (operation) {
    case task::backup:
        return QCoreApplication::translate("Fora.Deck",
                                           "Choose an empty destination. Check the source, including hidden files, "
                                           "then select what to copy. Files remain readable without Fora.Deck.");
    case task::verify:
        return QCoreApplication::translate("Fora.Deck", "Select the folder containing Fora.Deck.json. Check the bytes "
                                                        "of each listed file without the original computer.");
    case task::restore:
        return QCoreApplication::translate("Fora.Deck",
                                           "Select the folder containing Fora.Deck.json and an empty destination. Only "
                                           "files that pass verification can be restored.");
    case task::resume:
        return QCoreApplication::translate("Fora.Deck", "Select the original folder and the interrupted backup. Only "
                                                        "missing files matching the original checksums can be added.");
    case task::compare:
    case task::duplicates:
        return QCoreApplication::translate("Fora.Deck",
                                           "Read selected folders including hidden files. Compressed archives are not "
                                           "unpacked. Search and activity settings stay unchanged.");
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
        message += QCoreApplication::translate("Fora.Deck", " · Exact copies: %1 · Hard links: %2")
                       .arg(report.count(status::exact))
                       .arg(report.count(status::hard_link));
        if (report.operation == task::compare)
            message += QCoreApplication::translate("Fora.Deck", " · Review: %1 · Not found: %2 · Conflicts: %3")
                           .arg(report.count(status::similar) + report.count(status::edition))
                           .arg(report.count(status::missing))
                           .arg(report.count(status::conflict));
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
        message += "\n" + protection_text(report.history);
        if (report.history.limited)
            message += "\n" + QCoreApplication::translate("Fora.Deck",
                                                          "Change tracking is limited to 10,000 files per folder.");
    }
    if (report.partial)
        message += "\n" + QCoreApplication::translate(
                              "Fora.Deck", "Partial check. Counts cover only the files that could be checked.");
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
        selected = state;
        invalidateFilter();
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
    QComboBox *mode;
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

    task operation() const { return static_cast<task>(mode->currentData().toInt()); }
    QString source_path() const { return QDir::fromNativeSeparators(source->currentText()); }
    QString target_path() const { return QDir::fromNativeSeparators(target->text()); }
    int selected_row() const { return filtered.mapToSource(table->currentIndex()).row(); }

    void reset() {
        show_updates = false;
        if (operation() != task::compare || source_path() != album_source.path || target_path() != album_target.path) {
            album_source = {};
            album_target = {};
        }
        const QSignalBlocker blocked(consent);
        consent->setChecked(false);
        results.replace({});
        auto note = explanation(operation());
        if (operation() == task::compare &&
            normalized_path(target_path()) == normalized_path(archive::reference_folder(service.settings))) {
            const auto prior = archive::last_check(service.settings, source_path());
            if (prior.checked.isValid())
                note +=
                    "\n" +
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
        const bool from_backup = operation() == task::restore || operation() == task::verify;
        const bool empty_destination = operation() == task::backup || operation() == task::restore;
        source_title->setText(from_backup ? QCoreApplication::translate("Fora.Deck", "Backup")
                                          : QCoreApplication::translate("Fora.Deck", "Source"));
        target_title->setText(empty_destination ? QCoreApplication::translate("Fora.Deck", "Empty folder")
                                                : QCoreApplication::translate("Fora.Deck", "Archive"));
        source->setAccessibleName(source_title->text());
        target->setAccessibleName(target_title->text());
        source_picker->setAccessibleName(from_backup
                                             ? QCoreApplication::translate("Fora.Deck", "Choose the backup folder")
                                             : QCoreApplication::translate("Fora.Deck", "Choose the source folder"));
        target_picker->setAccessibleName(empty_destination
                                             ? QCoreApplication::translate("Fora.Deck", "Choose an empty folder")
                                             : QCoreApplication::translate("Fora.Deck", "Choose the archive folder"));
        const bool comparing = operation() == task::compare;
        const bool idle = !active && !service.profile_busy() && !service.restart_required();
        mode->setEnabled(idle);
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
        check->setEnabled(idle && consent->isChecked() && !source_path().isEmpty() &&
                          (!with_target || !target_path().isEmpty()));
        cancel->setVisible(bool(active));
        progress->setVisible(bool(active));
        const auto &report = results.result;
        const bool actions = with_target && !active && report.ready() &&
                             std::any_of(report.entries.cbegin(), report.entries.cend(),
                                         [](const archive::entry &item) { return item.can_copy(); });
        const bool populated = !active && report.ready() && !report.entries.isEmpty();
        filter->setVisible(populated);
        table->setVisible(populated);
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

    void populate_paths() {
        const auto current = source_path();
        const QSignalBlocker blocker(source);
        source->clear();
        for (const auto &path : archive::important_folders(service.settings))
            source->addItem(QDir::toNativeSeparators(path));
        if (!current.isEmpty())
            source->setEditText(QDir::toNativeSeparators(current));
        target->setText(QDir::toNativeSeparators(archive::reference_folder(service.settings)));
        reset();
    }

    void edit_folders();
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

void ArchiveView::edit_folders() {
    auto *dialog = new QDialog(this);
    dialog->setObjectName("archive_folders");
    dialog->setWindowTitle(QCoreApplication::translate("Fora.Deck", "Protected folders"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    prepare_dialog(dialog, context_for(service, this), {780, 650}, {420, 400});
    auto *layout = new QVBoxLayout(dialog);
    auto *page = new QWidget;
    auto *contents = new QVBoxLayout(page);
    contents->addWidget(
        label(QCoreApplication::translate("Fora.Deck", "Cleanup skips important folders, the reference archive and "
                                                       "your exclusions. Nothing is scanned or copied automatically."),
              "muted"));
    const auto list = [&](const QString &title, const QStringList &folders, const QString &name) {
        auto *items = new QListWidget;
        items->setObjectName(name);
        items->setAccessibleName(title);
        items->setMinimumHeight(appearance::scaled(service.settings, 80));
        items->setMaximumHeight(appearance::scaled(service.settings, 100));
        items->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        items->setTextElideMode(Qt::ElideMiddle);
        auto *header = new AdaptiveToolbar;
        auto *caption = label(title, "subheading");
        caption->setBuddy(items);
        header->addWidget(caption, 1);
        auto *add = button(QCoreApplication::translate("Fora.Deck", "Add folder…"), "quiet", "folder");
        auto *remove = button(QCoreApplication::translate("Fora.Deck", "Remove from list"), "quiet");
        remove->setEnabled(false);
        header->addWidget(add);
        header->addWidget(remove);
        contents->addLayout(header);
        contents->addWidget(items);
        auto append = [items](const QString &path) {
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
        connect(items, &QListWidget::currentRowChanged, dialog, [remove](int row) { remove->setEnabled(row >= 0); });
        connect(add, &QPushButton::clicked, dialog, [=] { append(QFileDialog::getExistingDirectory(dialog, title)); });
        connect(remove, &QPushButton::clicked, dialog, [=] { delete items->takeItem(items->currentRow()); });
        return items;
    };
    contents->addWidget(label(
        QCoreApplication::translate("Fora.Deck",
                                    "Comparing an important folder with the reference archive saves the last check and "
                                    "local fingerprints. Removing the folder from this list clears its record."),
        "muted"));
    auto *important = list(QCoreApplication::translate("Fora.Deck", "Important folders"),
                           archive::important_folders(service.settings), "archive_important");
    auto *excluded = list(QCoreApplication::translate("Fora.Deck", "Other cleanup exclusions"),
                          service.settings.value("archive/excluded").toStringList(), "archive_exclusions");
    auto *reference = new QLineEdit(QDir::toNativeSeparators(archive::reference_folder(service.settings)));
    reference->setReadOnly(true);
    reference->setObjectName("archive_reference");
    field(contents, QCoreApplication::translate("Fora.Deck", "Reference archive"), reference);
    auto *choose = button(QCoreApplication::translate("Fora.Deck", "Choose archive…"), nullptr, "folder");
    auto *forget = button(QCoreApplication::translate("Fora.Deck", "Forget archive"));
    auto *error = label({}, "muted");
    const auto remembered = std::make_shared<archive::folder>(archive::reference_location(service.settings));
    auto *reminder =
        new QCheckBox(QCoreApplication::translate("Fora.Deck", "Offer a check when the archive reconnects"));
    reminder->setObjectName("archive_reconnect");
    const auto refresh = [=] {
        const bool reliable = archive::supports_reminders(*remembered);
        reminder->setEnabled(reliable);
        reminder->setChecked(false);
        error->setText(remembered->valid() && !reliable
                           ? QCoreApplication::translate(
                                 "Fora.Deck",
                                 "No stable volume ID is available. Select this drive manually after reconnecting it.")
                           : QString{});
    };
    refresh();
    reminder->setChecked(archive::reconnect_reminder(service.settings).enabled());
    connect(choose, &QPushButton::clicked, dialog, [=] {
        const auto location = QFileDialog::getExistingDirectory(dialog, reference->accessibleName());
        if (location.isEmpty())
            return;
        const auto selected = archive::inspect_folder(location);
        if (!selected.valid()) {
            error->setText(
                QCoreApplication::translate("Fora.Deck", "Choose an accessible local folder without links."));
            return;
        }
        error->clear();
        *remembered = selected;
        reference->setText(QDir::toNativeSeparators(selected.path));
        refresh();
    });
    connect(forget, &QPushButton::clicked, dialog, [=] {
        *remembered = {};
        reference->clear();
        refresh();
    });
    settings_actions(contents, {choose, forget});
    contents->addWidget(reminder);
    contents->addWidget(label(
        QCoreApplication::translate("Fora.Deck", "While the app is running it checks the volume and folder IDs only. "
                                                 "Reading files and adding copies require your confirmation."),
        "muted"));
    contents->addWidget(error);
    layout->addWidget(ui_helpers::scroll(page), 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Save)->setText(QCoreApplication::translate("Fora.Deck", "Save"));
    buttons->button(QDialogButtonBox::Cancel)->setText(QCoreApplication::translate("Fora.Deck", "Cancel"));
    buttons->button(QDialogButtonBox::Save)->setProperty("primary", true);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, dialog, [=, this] {
        if (service.profile_busy() || service.restart_required())
            return;
        const auto collect = [](QListWidget *items) {
            QStringList folders;
            for (int i = 0; i < items->count(); ++i)
                folders.append(QDir::fromNativeSeparators(items->item(i)->text()));
            return folders;
        };
        const auto saved = archive::storage::save_protection(service.settings, collect(important), *remembered,
                                                             collect(excluded), reminder->isChecked());
        if (saved == archive::storage::save_result::unavailable) {
            error->setText(
                QCoreApplication::translate("Fora.Deck", "Connect the original archive or turn off the reminder."));
            return;
        }
        if (saved != archive::storage::save_result::saved) {
            error->setText(QCoreApplication::translate("Fora.Deck", "Cannot save protected folders."));
            return;
        }
        offered = {};
        was_offline = false;
        populate_paths();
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
    dialog->setWindowTitle(QCoreApplication::translate("Fora.Deck", "Review the reconnected archive"));
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    prepare_dialog(dialog, context_for(service, this), {680, 380}, {400, 280});
    auto *layout = new QVBoxLayout(dialog);
    const auto previous = archive::reference_folder(service.settings);
    if (normalized_path(previous) != normalized_path(offered.path))
        layout->addWidget(label(QCoreApplication::translate("Fora.Deck", "Previous archive path: %1")
                                    .arg(QDir::toNativeSeparators(previous)),
                                "muted"));
    layout->addWidget(label(QCoreApplication::translate("Fora.Deck", "Use this reference archive: %1")
                                .arg(QDir::toNativeSeparators(offered.path))));
    auto *originals = new QComboBox;
    originals->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    originals->setMinimumContentsLength(8);
    originals->setEditable(true);
    for (const auto &path : archive::important_folders(service.settings))
        originals->addItem(QDir::toNativeSeparators(path));
    if (!source_path().isEmpty() && operation() == task::compare)
        originals->setEditText(source->currentText());
    field(layout, QCoreApplication::translate("Fora.Deck", "Source"), originals);
    layout->addWidget(
        label(QCoreApplication::translate(
                  "Fora.Deck",
                  "Confirm the reference location, then start a new check. New or edited files will be highlighted "
                  "when a previous check is available. Nothing will be copied or removed automatically."),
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
            service.notify(QCoreApplication::translate("Fora.Deck", "The selected archive is no longer available."));
            dialog->reject();
            return;
        }
        service.settings.sync();
        mode->setCurrentIndex(mode->findData(int(task::compare)));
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
            return archive::compare(first, selected_album ? album : resolve(b), similarities, job, history,
                                    selected_album);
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
    }
    auto *warning = label(note);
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
    results.replace(worker.result());
    const auto &report = results.result;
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
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(2, 4, 2, 8);
    layout->setSpacing(8);
    auto *header = new AdaptiveToolbar;
    header->addWidget(label(QCoreApplication::translate("Fora.Deck", "Archives"), "heading"), 1);
    mode = new QComboBox;
    mode->setObjectName("archive_mode");
    mode->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Archive operation"));
    mode->addItem(QCoreApplication::translate("Fora.Deck", "Compare folders"), int(task::compare));
    mode->addItem(QCoreApplication::translate("Fora.Deck", "Find duplicates"), int(task::duplicates));
    mode->addItem(QCoreApplication::translate("Fora.Deck", "Back up or transfer"), int(task::backup));
    mode->addItem(QCoreApplication::translate("Fora.Deck", "Check a backup"), int(task::verify));
    mode->addItem(QCoreApplication::translate("Fora.Deck", "Restore to an empty folder"), int(task::restore));
    mode->addItem(QCoreApplication::translate("Fora.Deck", "Resume a backup"), int(task::resume));
    header->addWidget(mode);
    preferences = button(QCoreApplication::translate("Fora.Deck", "Protected folders…"), "quiet", "lock");
    preferences->setObjectName("archive_preferences");
    header->addWidget(preferences);
    layout->addLayout(header);
    review_updates = button(QCoreApplication::translate("Fora.Deck", "Archive reconnected · Review updates…"));
    review_updates->setObjectName("archive_review_updates");
    layout->addWidget(review_updates, 0, Qt::AlignLeft);

    auto *locations = new QGridLayout;
    source_title = label(QCoreApplication::translate("Fora.Deck", "Source"), "muted");
    source = new QComboBox;
    source->setEditable(true);
    source->setInsertPolicy(QComboBox::NoInsert);
    source->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    source->setMinimumContentsLength(8);
    source->setObjectName("archive_source");
    source->setAccessibleName(source_title->text());
    source_title->setBuddy(source);
    source_picker = button(QCoreApplication::translate("Fora.Deck", "Browse…"), nullptr, "folder");
    source_picker->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Choose the source folder"));
    locations->addWidget(source_title, 0, 0);
    locations->addWidget(source, 0, 1);
    locations->addWidget(source_picker, 0, 2);
    target_title = label(QCoreApplication::translate("Fora.Deck", "Archive"), "muted");
    target = new QLineEdit;
    target->setObjectName("archive_target");
    target->setAccessibleName(target_title->text());
    target_title->setBuddy(target);
    target_picker = button(QCoreApplication::translate("Fora.Deck", "Browse…"), nullptr, "folder");
    target_picker->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Choose the archive folder"));
    locations->addWidget(target_title, 1, 0);
    locations->addWidget(target, 1, 1);
    locations->addWidget(target_picker, 1, 2);
    locations->setColumnStretch(1, 1);
    layout->addLayout(locations);

    description = new QLineEdit;
    description->setObjectName("archive_description");
    description->setMaxLength(256);
    description->setPlaceholderText(
        QCoreApplication::translate("Fora.Deck", "Optional description saved with the files"));
    description->setAccessibleName(description->placeholderText());
    layout->addWidget(description);

    auto *options = new AdaptiveToolbar;
    consent = new QCheckBox(QCoreApplication::translate("Fora.Deck", "Read files for this check"));
    consent->setObjectName("archive_consent");
    consent->setProperty("foradeckPluginProtected", true);
    pictures = new QCheckBox(QCoreApplication::translate("Fora.Deck", "Compare pictures visually"));
    pictures->setChecked(true);
    options->addWidget(consent);
    options->addWidget(pictures);
    check = button(QCoreApplication::translate("Fora.Deck", "Check"), "primary");
    check->setObjectName("archive_check");
    cancel = button(QCoreApplication::translate("Fora.Deck", "Stop"));
    cancel->setObjectName("archive_stop");
    options->addWidget(check);
    options->addWidget(cancel);
    layout->addLayout(options);
    summary = label({}, "muted");
    summary->setObjectName("archive_summary");
    summary->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    layout->addWidget(summary);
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
    layout->addLayout(actions);
    layout->setAlignment(Qt::AlignTop);

    connect(preferences, &QPushButton::clicked, this, &ArchiveView::edit_folders);
    connect(review_updates, &QPushButton::clicked, this, &ArchiveView::review_reference);
    connect(mode, &QComboBox::currentIndexChanged, this, [this] {
        const auto &last = results.result;
        if ((operation() == task::verify || operation() == task::restore) &&
            (last.operation == task::backup || last.operation == task::resume) && last.target.valid()) {
            const auto previous = last.target.path;
            source->setEditText(QDir::toNativeSeparators(previous));
        }
        if (operation() == task::restore || operation() == task::backup)
            target->clear();
        else if (operation() == task::compare)
            target->setText(QDir::toNativeSeparators(archive::reference_folder(this->service.settings)));
        reset();
    });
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
                    "Fora.Deck", "Reference archive reconnected. Open Archives to check for changes."));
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
    populate_paths();
}
}

QWidget *archive_view(DesktopService &service, QWidget *parent) {
    auto *contents = new ArchiveView(service, parent);
    auto *area = ui_helpers::scroll(contents);
    area->setParent(parent);
    contents->setAutoFillBackground(false);
    return area;
}
