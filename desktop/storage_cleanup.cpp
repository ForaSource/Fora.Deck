#include <atomic>
#include <limits>
#include <memory>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressBar>
#include <QStandardPaths>
#include <QTableView>
#include <QtConcurrentRun>

#include "attachments.h"
#include "DesktopService.h"
#include "NotificationBanner.h"
#include "PathHelpers.h"
#include "storage_cleanup.h"
#include "StorageCleanup.h"
#include "UiHelpers.h"

namespace {
using namespace ui_helpers;
using storage_cleanup::issue;
using storage_cleanup::item;

storage_cleanup::protections capture(const DesktopService &service) {
    storage_cleanup::protections rules;
    rules.settings_file = service.settings.fileName();
    rules.downloads = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    rules.exclusions =
        archive::cleanup_exclusions(service.settings) + service.settings.value("files/exclusions").toStringList();
    rules.reference = archive::reference_location(service.settings);
    rules.linked = service.files->saved_path_keys();
    rules.linked.insert(QFileInfo(rules.settings_file).absolutePath());
    if (!service.files->index_database().isEmpty())
        rules.linked.insert(QFileInfo(service.files->index_database()).absolutePath());
    rules.linked.insert(service.library_path());
    rules.linked.insert(QCoreApplication::applicationFilePath());
    for (const auto &path : service.attachments->paths())
        rules.linked.insert(path);
    const auto &metadata = service.files->metadata_values();
    for (auto it = metadata.cbegin(); it != metadata.cend(); ++it)
        if (it.value().toMap().value("favorite").toBool())
            rules.linked.insert(it.key());
    const auto &catalog = service.catalog();
    for (auto it = catalog.file_usage.cbegin(); it != catalog.file_usage.cend(); ++it)
        rules.opened_seconds.insert(it.key(), it->last_used);
    for (const auto &app : catalog.applications)
        for (const auto &path : {app.path, app.executable_path, app.installation_directory, app.working_directory})
            if (!path.isEmpty())
                rules.linked.insert(path);
    for (const auto &workspace : catalog.workspaces)
        for (const auto &entry : workspace.items) {
            if (entry.kind == workspace_item_kind::file || entry.kind == workspace_item_kind::folder)
                rules.linked.insert(entry.target);
            else if (entry.kind == workspace_item_kind::url && QUrl(entry.target).isLocalFile())
                rules.linked.insert(QUrl(entry.target).toLocalFile());
        }
    return rules;
}

QString display_time(qint64 timestamp) {
    return timestamp > 0 ? QLocale().toString(QDateTime::fromMSecsSinceEpoch(timestamp), QLocale::ShortFormat)
                         : QStringLiteral("—");
}

QString opened(const item &row) {
    if (row.opened_seconds <= 0 || row.opened_seconds > std::numeric_limits<qint64>::max() / 1000)
        return QStringLiteral("—");
    return display_time(row.opened_seconds * 1000);
}

class CleanupRows final : public QAbstractTableModel {
    Q_DECLARE_TR_FUNCTIONS(StorageCleanupDialog)
    QVector<int> visible;

public:
    storage_cleanup::review list;
    QSet<int> selected;
    qint64 allocated = 0;
    bool locked = false;
    explicit CleanupRows(QObject *parent) : QAbstractTableModel(parent) {}

    static QString description(const item &row) {
        QStringList parts;
        if (row.why.download)
            parts.append(tr("Download"));
        if (row.why.installer)
            parts.append(tr("Installer"));
        if (row.why.large)
            parts.append(tr("Large file"));
        if (row.why.old)
            parts.append(tr("Unchanged for %1 days").arg(storage_cleanup::unchanged_days));
        if (row.archived.verified())
            parts.append(tr("Verified copy on another drive"));
        else if (row.why.needs_copy)
            parts.append(tr("Review retention · copy required"));
        return parts.join(" · ");
    }

    static QString details(const item &row) {
        QString result =
            QDir::toNativeSeparators(row.file.path) + '\n' +
            tr("%1 on disk (%2 bytes) · %3")
                .arg(QLocale().formattedDataSize(row.file.allocated), QLocale().toString(row.file.allocated),
                     description(row)) +
            '\n' + tr("Modified %1 · Last opened via Fora.Deck %2").arg(display_time(row.file.modified), opened(row));
        if (row.archived.verified())
            result += '\n' + tr("Verified copy in %1").arg(QDir::toNativeSeparators(row.archived.path));
        return result;
    }

    void filter(int category) {
        beginResetModel();
        // Never allow a hidden selection to survive a filter change.
        selected.clear();
        allocated = 0;
        visible.clear();
        for (int i = 0; i < list.files.size(); ++i) {
            const auto &why = list.files.at(i).why;
            if (category == 0 || (category == 1 && why.download) || (category == 2 && why.installer) ||
                (category == 3 && why.large) || (category == 4 && why.old))
                visible.append(i);
        }
        endResetModel();
    }

    int rowCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : int(visible.size()); }
    int columnCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : 6; }
    int source(const QModelIndex &index) const { return index.isValid() ? visible.value(index.row(), -1) : -1; }
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        return QStringList{
            tr("File"), tr("On disk"), tr("Reason for review"), tr("Modified"), tr("Last opened via Fora.Deck"),
            tr("Path")}
            .value(section);
    }
    QVariant data(const QModelIndex &index, int role) const override {
        const auto id = source(index);
        if (id < 0)
            return {};
        const auto &row = list.files.at(id);
        if (role == Qt::CheckStateRole && !index.column() && row.selectable())
            return selected.contains(id) ? Qt::Checked : Qt::Unchecked;
        if (role == Qt::ToolTipRole)
            return details(row).toHtmlEscaped();
        if (role != Qt::DisplayRole)
            return {};
        switch (index.column()) {
        case 0:
            return QFileInfo(row.file.path).fileName();
        case 1:
            return QLocale().formattedDataSize(row.file.allocated);
        case 2:
            return description(row);
        case 3:
            return display_time(row.file.modified);
        case 4:
            return opened(row);
        case 5:
            return QDir::toNativeSeparators(row.file.path);
        default:
            return {};
        }
    }
    Qt::ItemFlags flags(const QModelIndex &index) const override {
        auto result = QAbstractTableModel::flags(index);
        const auto id = source(index);
        if (!locked && id >= 0 && !index.column() && list.files.at(id).selectable())
            result |= Qt::ItemIsUserCheckable;
        return result;
    }
    bool setData(const QModelIndex &index, const QVariant &value, int role) override {
        if (role != Qt::CheckStateRole || !(flags(index) & Qt::ItemIsUserCheckable) ||
            (value.toInt() != Qt::Unchecked && value.toInt() != Qt::Checked))
            return false;
        const auto id = source(index);
        const auto amount = list.files.at(id).file.allocated;
        if (value.toInt() == Qt::Checked && !selected.contains(id)) {
            if (amount < 0 || amount > std::numeric_limits<qint64>::max() - allocated)
                return false;
            selected.insert(id);
            allocated += amount;
        } else if (value.toInt() == Qt::Unchecked && selected.remove(id))
            allocated -= amount;
        emit dataChanged(index, index, {Qt::CheckStateRole});
        return true;
    }
    void checked(const QModelIndex &index, storage_cleanup::copy proof) {
        const auto id = source(index);
        if (id < 0)
            return;
        auto &row = list.files[id];
        if (selected.remove(id))
            allocated -= row.file.allocated;
        row.archived = std::move(proof);
        emit dataChanged(this->index(index.row(), 0), this->index(index.row(), columnCount() - 1));
    }
    void discard_checks() {
        // A failed batch check does not tell us which earlier proofs still hold.
        // Include hidden rows, so changing the category cannot bring a proof back.
        selected.clear();
        allocated = 0;
        for (auto &row : list.files)
            row.archived = {};
        if (rowCount())
            emit dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1));
    }
};

class StorageCleanupDialog final : public QDialog {
    Q_DECLARE_TR_FUNCTIONS(StorageCleanupDialog)
    DesktopService &service;
    QPointer<QWidget> owner;
    std::function<void()> changed;
    CleanupRows model{this};
    QTableView *table = new QTableView;
    QComboBox *category = new QComboBox;
    QLabel *summary = label({}, "caption");
    QLabel *detail = label({});
    QLabel *status = label({});
    QProgressBar *progress = new QProgressBar;
    QPushButton *check = button(tr("Check archived copy…"));
    QPushButton *review = button(tr("Review selected files"), "primary");
    QPushButton *close = button(tr("Close"), "quiet");
    NotificationBanner *notice;
    std::shared_ptr<std::atomic_bool> stop;
    bool finished = false;
    bool invalid = false;

    bool available() const {
        return service.is_ready() && !service.profile_busy() && !service.restart_required() &&
               service.settings.status() == QSettings::NoError && !service.settings.property("profile_locked").toBool();
    }

    static QString explain(issue problem) {
        switch (problem) {
        case issue::unavailable:
            return tr("The folder or drive is unavailable. Measure it again.");
        case issue::protections_changed:
            return tr("Protection settings or library links changed. Start a new review.");
        case issue::protected_location:
            return tr("A protected location changed or is unavailable on this drive. Check protected folders and "
                      "file search exclusions before reviewing again.");
        case issue::unsafe:
        case issue::stale:
            return tr("A file, link, permission or location changed. Measure the folder again.");
        case issue::no_selection:
            return tr("Check the files to review.");
        case issue::overflow:
            return tr("The selected size could not be verified.");
        case issue::needs_copy:
            return tr("Check the archived copy on an independent drive first.");
        case issue::outside_archive:
            return tr("Choose a regular file in the folder with copies.");
        case issue::unconfirmed_drives:
            return tr("The copies are on the same drive or drive independence could not be verified.");
        case issue::different_contents:
            return tr("The files differ or could not be read completely.");
        case issue::cancelled:
            return tr("Stopped at your request.");
        case issue::trash_unavailable:
            return tr("The system could not confirm a move to Trash. Check the original location and Trash.");
        case issue::none:
            return {};
        }
        return {};
    }

    void update_controls() {
        const bool enabled = !stop && !finished && !invalid && available() && model.list.ready();
        model.locked = !enabled;
        category->setEnabled(enabled);
        table->setEnabled(!stop && !finished && !invalid);
        const auto row = model.source(table->currentIndex());
        check->setEnabled(enabled && row >= 0 && model.list.rules.reference.valid());
        review->setEnabled(enabled && !model.selected.isEmpty());
        close->setText(stop ? tr("Stop") : tr("Close"));
        progress->setVisible(bool(stop));
        if (finished || stop)
            return;
        if (invalid) {
            status->setText(explain(issue::protections_changed));
            return;
        }
        detail->setText(row >= 0 ? CleanupRows::details(model.list.files.at(row)) : QString{});
        summary->setText(tr("Shown %1 · Selected %2 · Selected size on disk %3")
                             .arg(model.rowCount())
                             .arg(model.selected.size())
                             .arg(QLocale().formattedDataSize(model.allocated)));
    }

    void invalidate() {
        invalid = true;
        model.discard_checks();
        detail->clear();
        summary->clear();
        if (stop)
            stop->store(true);
        if (auto *prompt = findChild<QDialog *>("storage_cleanup_confirmation"))
            prompt->reject();
        update_controls();
    }

    template <typename Work, typename Done> void run(const QString &label, Work task, Done done) {
        using result = std::invoke_result_t<Work, const archive::control &>;
        if (stop || finished || invalid || !available())
            return;
        stop = std::make_shared<std::atomic_bool>(false);
        status->setText(label);
        notice->dismiss();
        update_controls();
        auto *watcher = new QFutureWatcher<result>(this);
        connect(watcher, &QFutureWatcher<result>::finished, this, [this, watcher, done = std::move(done)]() mutable {
            auto value = watcher->result();
            watcher->deleteLater();
            stop.reset();
            status->clear();
            done(std::move(value));
            update_controls();
        });
        watcher->setFuture(QtConcurrent::run([token = stop, task = std::move(task)] {
            const archive::control job{[token] { return token->load(); }, {}};
            return task(job);
        }));
    }

    void confirm(const QString &title, const QString &note, const QString &paths, const QString &action,
                 std::function<void()> approved) {
        auto *dialog = new QDialog(this);
        dialog->setObjectName("storage_cleanup_confirmation");
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setProperty("foradeckPluginProtected", true);
        dialog->setWindowTitle(title);
        ui_context context;
        context.settings = &service.settings;
        prepare_dialog(dialog, context, {750, 510}, {460, 360});
        auto *outer = new QVBoxLayout(dialog);
        auto *contents = new QWidget;
        auto *body = settings_layout(contents, title);
        body->setContentsMargins(10, 4, 10, 8);
        auto *warning = label(note);
        warning->setObjectName("cleanup_confirmation_note");
        body->addWidget(warning);
        auto *details = new QPlainTextEdit;
        details->setObjectName("cleanup_confirmation_files");
        details->setAccessibleName(tr("Files for this operation"));
        details->setReadOnly(true);
        details->setTabChangesFocus(true);
        details->setMinimumHeight(appearance::scaled(service.settings, 100));
        details->setPlainText(paths);
        body->addWidget(details, 1);
        outer->addWidget(ui_helpers::scroll(contents), 1);
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
        auto *proceed = buttons->addButton(action, QDialogButtonBox::AcceptRole);
        proceed->setObjectName("cleanup_confirm");
        proceed->setAutoDefault(false);
        auto *cancel = buttons->button(QDialogButtonBox::Cancel);
        cancel->setText(QCoreApplication::translate("Fora.Deck", "Cancel"));
        cancel->setDefault(true);
        outer->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
        connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
        connect(dialog, &QDialog::accepted, this, [this, approved = std::move(approved)] {
            if (available() && !invalid && !finished && !stop)
                approved();
        });
        dialog->open();
    }

    void check_copy() {
        const auto index = table->currentIndex();
        const auto id = model.source(index);
        if (id < 0 || !check->isEnabled())
            return;
        const auto peer =
            QFileDialog::getOpenFileName(this, tr("Choose the archived copy"), model.list.rules.reference.path, {},
                                         nullptr, QFileDialog::DontResolveSymlinks);
        if (peer.isEmpty() || !available() || invalid)
            return;
        const auto paths =
            QDir::toNativeSeparators(model.list.files.at(id).file.path) + '\n' + QDir::toNativeSeparators(peer);
        confirm(tr("Verify an archived copy"),
                tr("Allow reading both files byte for byte? They will be checked again before moving the selected file "
                   "to Trash. The archive stays in place."),
                paths, tr("Read and compare"), [this, index, id, peer] {
                    if (model.source(index) != id)
                        return;
                    run(
                        tr("Checking the drives and file contents…"),
                        [list = model.list, id, peer, rules = capture(service)](const archive::control &job) {
                            return storage_cleanup::verify_copy(list, id, peer, rules, job);
                        },
                        [this, index, id](storage_cleanup::copy proof) {
                            if (model.source(index) != id || invalid)
                                return;
                            if (proof.error != issue::none)
                                notice->show_message(explain(proof.error));
                            model.checked(index, std::move(proof));
                        });
                });
    }

    void completed(const storage_cleanup::outcome &result, const storage_cleanup::selection &chosen) {
        finished = true;
        model.discard_checks();
        const auto size = [](qint64 bytes) { return QLocale().formattedDataSize(bytes); };
        const auto measured = [&](std::optional<qint64> bytes) { return bytes ? size(*bytes) : QStringLiteral("—"); };
        summary->setText(tr("Moved to Trash %1 of %2 · Selected size %3 · Moved size %4")
                             .arg(result.moved.size())
                             .arg(chosen.approved.files.size())
                             .arg(size(chosen.allocated), size(result.moved_bytes)));
        QString delta = QStringLiteral("—");
        if (result.free_before && result.free_after) {
            const auto bytes = *result.free_after - *result.free_before;
            delta = (bytes > 0 ? QStringLiteral("+") : bytes < 0 ? QStringLiteral("−") : QString{}) + size(qAbs(bytes));
        }
        detail->setText(tr("Free before %1 · Free after %2 · Measured change %3")
                            .arg(measured(result.free_before), measured(result.free_after), delta));
        QString message = explain(result.error);
        if (!result.stopped_at.isEmpty())
            message += '\n' + QDir::toNativeSeparators(result.stopped_at);
        if (!message.isEmpty())
            message += '\n';
        status->setText(message + tr("Trash can still occupy space on this drive. Other programs can also change the "
                                     "measured free space. Trash was not emptied."));
        if (changed && owner)
            changed();
    }

    void review_selection() {
        if (!review->isEnabled())
            return;
        const auto rows = model.selected;
        run(
            tr("Rechecking files, links and drive identity…"),
            [list = model.list, rows, rules = capture(service)](const archive::control &job) {
                return storage_cleanup::prepare(list, rows, rules, job);
            },
            [this, rows](const storage_cleanup::selection &chosen) {
                if (invalid || rows != model.selected)
                    return;
                if (!chosen.ready()) {
                    model.discard_checks();
                    notice->show_message(explain(chosen.approved.error));
                    return;
                }
                QStringList paths;
                for (const auto &entry : chosen.approved.files)
                    paths.append(CleanupRows::details(entry));
                const auto note =
                    tr("Move this selection to Trash? %1 selected · %2 on disk (%3 bytes). On this drive, expect 0 "
                       "bytes freed now. Emptying Trash later could free about %2. Unverified files may be unique. "
                       "The move stops on any error. Fora.Deck never empties Trash.")
                        .arg(paths.size())
                        .arg(QLocale().formattedDataSize(chosen.allocated), QLocale().toString(chosen.allocated));
                confirm(tr("Review the move to Trash"), note, paths.join("\n\n"), tr("Move to Trash"),
                        [this, chosen, rows] {
                            if (rows != model.selected)
                                return;
                            run(
                                tr("Checking again and moving selected files to Trash…"),
                                [chosen, rules = capture(service)](const archive::control &job) {
                                    return storage_cleanup::move_to_trash(chosen, rules, job);
                                },
                                [this, chosen](const storage_cleanup::outcome &result) { completed(result, chosen); });
                        });
            });
    }

    void reject() override {
        if (stop) {
            stop->store(true);
            status->setText(tr("Stopping…"));
        } else
            QDialog::reject();
    }

public:
    StorageCleanupDialog(DesktopService &service, const storage_survey::snapshot &measurement, QWidget *parent,
                         std::function<void()> changed)
        : QDialog(parent), service(service), owner(parent), changed(std::move(changed)),
          notice(new NotificationBanner(service.settings)) {
        setAttribute(Qt::WA_DeleteOnClose);
        setObjectName("storage_cleanup_review");
        setWindowTitle(tr("Review files"));
        ui_context context;
        context.settings = &service.settings;
        prepare_dialog(this, context, {1100, 700}, {460, 360});
        auto *outer = new QVBoxLayout(this);
        auto *contents = new QWidget;
        auto *body = settings_layout(contents, windowTitle());
        auto *root = label(tr("Measured %1 · %2")
                               .arg(QLocale().toString(measurement.measured.toLocalTime(), QLocale::ShortFormat),
                                    QDir::toNativeSeparators(measurement.root.path)),
                           "caption");
        root->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        root->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        body->addWidget(root);
        body->addWidget(label(tr("Only measured files are shown. Protected items and personal media are omitted. An "
                                 "old modification date alone does not mean a file is safe to remove."),
                              "muted"));
        if (measurement.limited || measurement.skipped_count)
            body->addWidget(
                label(tr("The measurement is incomplete. Some locations could not be checked."), "caption"));
        category->setObjectName("cleanup_category");
        category->setAccessibleName(tr("Reason for review"));
        category->addItems({tr("All review items"), tr("Downloads"), tr("Installers"),
                            tr("At least %1 on disk").arg(QLocale().formattedDataSize(storage_cleanup::large_bytes)),
                            tr("Unchanged for %1 days").arg(storage_cleanup::unchanged_days)});
        auto *filters = new AdaptiveToolbar;
        filters->addWidget(category);
        filters->addWidget(summary, 1);
        body->addLayout(filters);
        table->setObjectName("cleanup_files");
        table->setTabKeyNavigation(false);
        table->setProperty("workspace_table", true);
        table->setAccessibleName(tr("Files to review"));
        table->setSelectionBehavior(QAbstractItemView::SelectRows);
        table->setSelectionMode(QAbstractItemView::SingleSelection);
        table->setModel(&model);
        table->setMinimumHeight(appearance::scaled(service.settings, 155));
        table->verticalHeader()->hide();
        table->horizontalHeader()->setResizeContentsPrecision(24);
        table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
        table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Interactive);
        table->horizontalHeader()->setSectionResizeMode(5, QHeaderView::Interactive);
        table->setColumnWidth(0, appearance::scaled(service.settings, 225));
        table->setColumnWidth(5, appearance::scaled(service.settings, 320));
        table->setTextElideMode(Qt::ElideMiddle);
        table->setWordWrap(false);
        body->addWidget(table, 1);
        summary->setObjectName("cleanup_summary");
        detail->setObjectName("cleanup_details");
        status->setObjectName("cleanup_status");
        for (auto *text : {detail, status}) {
            text->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
            text->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
            body->addWidget(text);
        }
        body->addWidget(label(
            tr("Documents and files shown only because of age require a verified copy on an independent drive. "
               "Choose the folder with copies in Backup and restore → Folder protection. A dash means no known date."),
            "muted"));
        outer->addWidget(ui_helpers::scroll(contents), 1);
        progress->setRange(0, 0);
        outer->addWidget(progress);
        outer->addWidget(notice);
        check->setObjectName("cleanup_check_copy");
        review->setObjectName("cleanup_review_selection");
        close->setObjectName("cleanup_close");
        settings_actions(outer, {check, review, close});
        connect(close, &QPushButton::clicked, this, &StorageCleanupDialog::reject);
        connect(check, &QPushButton::clicked, this, &StorageCleanupDialog::check_copy);
        connect(review, &QPushButton::clicked, this, &StorageCleanupDialog::review_selection);
        connect(category, &QComboBox::currentIndexChanged, this, [this](int value) {
            model.filter(value);
            update_controls();
        });
        connect(&model, &QAbstractTableModel::dataChanged, this, [this] { update_controls(); });
        connect(table->selectionModel(), &QItemSelectionModel::currentChanged, this, [this] { update_controls(); });
        connect(&service, &DesktopService::appearance_changed, notice, &NotificationBanner::refresh_appearance);
        const auto revalidate = [this] {
            if (!finished && (!available() || (model.list.ready() && model.list.rules != capture(this->service))))
                invalidate();
        };
        connect(&service, &DesktopService::profile_state_changed, this, revalidate);
        connect(&service, &DesktopService::catalog_changed, this, revalidate);
        connect(&service, &DesktopService::appearance_changed, this, revalidate);
        connect(service.attachments, &AttachmentSet::changed, this, revalidate);
        connect(service.files, &FileManager::saved_paths_changed, this, revalidate);
        connect(service.files, &FileManager::metadata_changed, this, revalidate);
        run(
            tr("Reviewing the measured files…"),
            [measurement, rules = capture(service)](const archive::control &job) {
                return storage_cleanup::inspect(measurement, rules, job);
            },
            [this](storage_cleanup::review list) {
                if (list.error != issue::none)
                    status->setText(explain(list.error));
                else if (list.files.isEmpty())
                    status->setText(tr("No eligible files were found in this measurement."));
                if (list.rules != capture(this->service))
                    invalid = true;
                model.list = std::move(list);
                model.filter(category->currentIndex());
            });
    }

    ~StorageCleanupDialog() override {
        if (stop)
            stop->store(true);
    }
};
}

void show_storage_cleanup(DesktopService &service, const storage_survey::snapshot &measurement, QWidget *parent,
                          std::function<void()> changed) {
    if (!parent || !measurement.ready() || !service.is_ready() || service.profile_busy() ||
        service.restart_required() || service.settings.status() != QSettings::NoError ||
        service.settings.property("profile_locked").toBool())
        return;
    (new StorageCleanupDialog(service, measurement, parent, std::move(changed)))->open();
}
