#include <atomic>
#include <memory>
#include <QCheckBox>
#include <QComboBox>
#include <QFileDialog>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QSettings>
#include <QShowEvent>
#include <QStorageInfo>
#include <QTabBar>
#include <QTabWidget>
#include <QtConcurrentRun>
#include <QTimer>
#include <QTreeWidget>

#include "DesktopService.h"
#include "PathHelpers.h"
#include "storage_cleanup.h"
#include "storage_view.h"
#include "StorageSurvey.h"
#include "UiHelpers.h"

namespace {
using namespace ui_helpers;
using namespace storage_survey;

QString bytes(qint64 value) {
    return QLocale{}.formattedDataSize(value);
}

QString delta(qint64 value) {
    return (value > 0 ? "+" : value < 0 ? "−" : "") + bytes(qAbs(value));
}

QString when(const QDateTime &date) {
    return QLocale{}.toString(date.toLocalTime(), QLocale::ShortFormat);
}

bool can_revisit(const archive::folder &root, qint64 created) {
    if (!current_scope(root, created))
        return false;
#ifdef Q_OS_WIN
    // Attribute access alone does not grant permission to list a directory.
    std::error_code error;
    std::filesystem::directory_iterator probe(filesystem_path(root.path), error);
    return !error;
#else
    const QFileInfo info(root.path);
    return info.isReadable() && info.isExecutable();
#endif
}

struct inventory {
    QVector<volume> drives;
    summary last;
    bool same_folder = true;
};

struct selection {
    archive::folder root;
    bool entire_volume = false;
};

struct observation {
    snapshot result;
    comparison change;
    QHash<QString, QVector<qsizetype>> children;
};

struct progress {
    std::atomic_bool cancelled{false};
    std::atomic<qint64> visited{0};
};

class StorageView final : public QWidget {
    Q_DECLARE_TR_FUNCTIONS(StorageView)
    DesktopService &service;
    QComboBox *drives = new QComboBox;
    QPushButton *refresh = button(tr("Refresh"), "quiet", "refresh");
    QPushButton *whole = button(tr("Measure drive…"), "quiet");
    QProgressBar *bar = new QProgressBar;
    QLabel *capacity = label({}, "muted");
    QLineEdit *scope = new QLineEdit;
    QPushButton *choose = button(tr("Browse…"), "quiet", "folder");
    QPushButton *start = button(tr("Measure"), "primary");
    QPushButton *stop = button(tr("Cancel"));
    QCheckBox *save = new QCheckBox(tr("Save this measurement for comparison"));
    QPushButton *clear = button(tr("Clear history"), "quiet");
    QPushButton *cleanup = button(tr("Review files"), "quiet");
    QLabel *status = label({});
    QLabel *breakdown = label({}, "muted");
    QTabWidget *tabs = new QTabWidget;
    QTreeWidget *folders = new QTreeWidget;
    QTreeWidget *types = new QTreeWidget;
    QTreeWidget *growth = new QTreeWidget;
    QLabel *changes = label({}, "muted");
    QLabel *caveat = label({}, "muted");
    QPlainTextEdit *skips = new QPlainTextEdit;
    QTimer tick{this};
    QVector<volume> choices;
    observation current;
    summary last;
    std::shared_ptr<progress> state;
    bool pending = false;
    bool busy = false;

    bool available() const {
        return !service.profile_busy() && !service.restart_required() &&
               !service.settings.property("profile_locked").toBool() && service.settings.status() == QSettings::NoError;
    }

    void actions() {
        const bool ready = !busy && !pending && available();
        drives->setEnabled(ready && !choices.isEmpty());
        refresh->setEnabled(ready);
        whole->setEnabled(ready && drives->currentIndex() >= 0);
        choose->setEnabled(ready);
        scope->setEnabled(ready);
        save->setEnabled(ready);
        clear->setEnabled(ready);
        clear->setVisible(last.measured.isValid());
        start->setVisible(!busy);
        start->setEnabled(ready && QDir::isAbsolutePath(scope->text()));
        stop->setVisible(busy);
        cleanup->setVisible(current.result.ready() && !current.result.files.isEmpty());
        cleanup->setEnabled(ready && current.result.ready() && !current.result.limited);
    }

    void reset() {
        current = {};
        tabs->hide();
        breakdown->hide();
        folders->clear();
        types->clear();
        growth->clear();
        skips->clear();
        save->setChecked(false);
        status->setText(last.measured.isValid()
                            ? tr("Last saved on %1 · %2 in %3")
                                  .arg(when(last.measured), bytes(last.allocated), QDir::toNativeSeparators(last.root))
                            : tr("Choose a folder to see which files and folders take up space."));
        actions();
    }

    void discard_unavailable() {
        reset();
        status->setText(QCoreApplication::translate(
            "Fora.Deck", "The selected folder or drive changed or is unavailable. Choose it again."));
    }

    void show_capacity() {
        const int row = drives->currentIndex();
        bar->setVisible(row >= 0);
        if (row < 0) {
            capacity->setText(tr("No local drive is available."));
            return;
        }
        const auto &drive = choices.at(row);
        const auto used = drive.total - drive.free;
        auto text = tr("%1 used · %2 free · %3 total").arg(bytes(used), bytes(drive.free), bytes(drive.total));
        if (drive.available >= 0 && drive.available < drive.free)
            text += tr(" · %1 available to this account").arg(bytes(drive.available));
        capacity->setText(text);
        bar->setAccessibleDescription(text);
        bar->setValue(qRound(1000.0 * static_cast<double>(used) / static_cast<double>(drive.total)));
    }

    void load_drives() {
        if (pending || busy || !available())
            return;
        pending = true;
        actions();
        auto *watcher = new QFutureWatcher<inventory>(this);
        connect(watcher, &QFutureWatcher<inventory>::finished, this, [this, watcher] {
            watcher->deleteLater();
            pending = false;
            if (!available()) {
                actions();
                return;
            }
            const auto prior = current.result.ready() ? current.result.root.volume : drives->currentData().toString();
            const auto result = watcher->result();
            choices = result.drives;
            last = result.last;
            {
                const QSignalBlocker block(drives);
                drives->clear();
                for (const auto &drive : std::as_const(choices)) {
                    const auto path = QDir::toNativeSeparators(drive.path);
                    drives->addItem(drive.label.isEmpty() || drive.label == path ? path : drive.label + " · " + path,
                                    drive.device);
                }
                drives->setCurrentIndex(qMax(0, drives->findData(prior)));
            }
            show_capacity();
            if (current.result.ready() && drives->findData(prior) < 0) {
                reset();
                status->setText(tr("The measured drive is unavailable. Reconnect it and measure again."));
            } else if (current.result.ready() && !result.same_folder)
                discard_unavailable();
            else if (!current.result.ready())
                reset();
            actions();
        });
        watcher->setFuture(QtConcurrent::run(
            [path = service.settings.fileName(), root = current.result.root, created = current.result.root_created] {
                return inventory{volumes(), latest(QSettings(path, QSettings::IniFormat)),
                                 !root.valid() || can_revisit(root, created)};
            }));
    }

    QString group(const QString &name) const {
        static const QHash<QString, QString> names{{"images", tr("Images")},
                                                   {"video", tr("Video")},
                                                   {"audio", tr("Audio")},
                                                   {"documents", tr("Documents")},
                                                   {"archives", tr("Archives and disk images")},
                                                   {"installers", tr("Installers and executables")},
                                                   {"directories", tr("Directory data")},
                                                   {"other", tr("Other files")}};
        return names.value(name);
    }

    static QTreeWidgetItem *row(const QString &name, qint64 allocated, qint64 files) {
        auto *item = new QTreeWidgetItem(
            QStringList{name, files ? QLocale{}.toString(files) : QStringLiteral("—"), bytes(allocated)});
        item->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
        item->setTextAlignment(2, Qt::AlignRight | Qt::AlignVCenter);
        item->setToolTip(0, name.toHtmlEscaped());
        item->setToolTip(2, QLocale{}.toString(allocated));
        return item;
    }

    void populate(QTreeWidgetItem *parent) {
        if (parent->childCount() || !parent->data(0, Qt::UserRole).isValid())
            return;
        const auto &all = current.result.folders;
        const auto &folder = all.at(parent->data(0, Qt::UserRole).toLongLong());
        const auto children = current.children.value(folder.name);
        auto direct = folder.allocated;
        auto files = folder.files;
        qint64 remaining = 0;
        qint64 other_files = 0;
        for (const auto index : children) {
            const auto &child = all.at(index);
            direct -= child.allocated;
            files -= child.files;
            if (parent->childCount() >= 100) {
                remaining += child.allocated;
                other_files += child.files;
                continue;
            }
            auto *item = row(QFileInfo(child.name).fileName(), child.allocated, child.files);
            item->setToolTip(0, QDir::toNativeSeparators(child.name).toHtmlEscaped());
            item->setData(0, Qt::UserRole, index);
            if (current.children.contains(child.name))
                item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
            parent->addChild(item);
        }
        if (children.size() > 100)
            parent->addChild(row(tr("Other folders · %1").arg(children.size() - 100), remaining, other_files));
        if (direct || files)
            parent->addChild(row(tr("Files here and directory data"), direct, files));
    }

    void show_changes() {
        const auto &result = current.result;
        const auto &change = current.change;
        growth->clear();
        growth->setVisible(!change.growth.isEmpty());
        if (!change.previous.isValid()) {
            changes->setText(
                change.saved
                    ? tr("First saved measurement for this folder and drive. Measure again to see changes.")
                    : tr("No earlier measurement for this folder and drive. Earlier changes cannot be reconstructed."));
            caveat->clear();
            return;
        }
        changes->setText(tr("%1 → %2 · Measured space %3 · Free on drive %4")
                             .arg(when(change.previous), when(result.measured), delta(change.allocated_change),
                                  delta(change.free_change)));
        for (const auto &[path, size] : change.growth) {
            const auto native = QDir::toNativeSeparators(path);
            auto *item = new QTreeWidgetItem(growth, {native, delta(size)});
            item->setToolTip(0, native.toHtmlEscaped());
            item->setTextAlignment(1, Qt::AlignRight | Qt::AlignVCenter);
        }
        caveat->setText(tr("Moved or renamed · %1 (%2). Skipped before · %3. Skipped now · %4. "
                           "Uncertain changes · %5. Other activity can also change free space.")
                            .arg(change.moved)
                            .arg(bytes(change.moved_bytes))
                            .arg(change.previous_skips)
                            .arg(result.skipped_count)
                            .arg(change.unchecked));
    }

    void show_result() {
        const auto &result = current.result;
        const auto &change = current.change;
        const auto drive = drives->findData(result.root.volume);
        if (drive >= 0) {
            const QSignalBlocker block(drives);
            drives->setCurrentIndex(drive);
            choices[drive].total = result.total;
            choices[drive].free = result.free;
            choices[drive].available = result.available;
            show_capacity();
        } else {
            // A folder can be on a drive connected after this page was opened.
            // Never pair its survey with the capacity of the previous drive.
            drives->setCurrentIndex(-1);
            bar->hide();
            capacity->clear();
            load_drives();
        }
        status->setText(tr("Measured %1 · File count %2 · %3")
                            .arg(bytes(result.allocated))
                            .arg(result.files.size() - result.linked)
                            .arg(when(result.measured)));
        auto description = tr("Unchecked or outside this folder · %1. Skipped · %2. Extra hard links · %3.")
                               .arg(bytes(result.unchecked()))
                               .arg(result.skipped_count)
                               .arg(result.linked);
        if (result.limited)
            description += " " + tr("Measurement limit reached. Choose a smaller folder.");
        if (change.saved)
            description += " " + tr("Saved locally.");
        breakdown->setText(description);
        breakdown->show();
        folders->clear();
        for (qsizetype index = 0; index < result.folders.size(); ++index) {
            const auto &root = result.folders.at(index);
            if (root.name != result.root.path)
                continue;
            auto *item = row(QDir::toNativeSeparators(root.name), root.allocated, root.files);
            item->setData(0, Qt::UserRole, index);
            folders->addTopLevelItem(item);
            populate(item);
            item->setExpanded(true);
            break;
        }
        types->clear();
        for (const auto &type : result.categories)
            types->addTopLevelItem(row(group(type.name), type.allocated, type.files));
        show_changes();
        QStringList skipped;
        for (const auto &path : result.skipped)
            skipped.append(QDir::toNativeSeparators(path));
        skips->setPlainText(skipped.join('\n'));
        tabs->setTabVisible(3, result.skipped_count > 0);
        tabs->show();
        if (!change.error.isEmpty())
            service.notify(change.error);
    }

    void run(const archive::folder &root, bool remember, bool after_cleanup = false) {
        const auto before = current.result.free;
        busy = true;
        state = std::make_shared<progress>();
        tick.start();
        actions();
        status->setText(tr("Measuring…"));
        auto *watcher = new QFutureWatcher<observation>(this);
        connect(watcher, &QFutureWatcher<observation>::finished, this, [this, watcher, before, after_cleanup] {
            watcher->deleteLater();
            tick.stop();
            busy = false;
            save->setChecked(false);
            current = watcher->result();
            if (!current.result.ready() || !available()) {
                const auto message = current.result.error;
                reset();
                status->setText(message.isEmpty() ? tr("Measurement cancelled.") : message);
            } else {
                if (current.change.saved)
                    last = {current.result.root.path, current.result.measured,      current.result.allocated,
                            current.result.free,      current.result.skipped_count, current.change.growth};
                show_result();
                if (after_cleanup)
                    status->setText(status->text() + " · " +
                                    tr("Free space change since the previous measurement %1")
                                        .arg(delta(current.result.free - before)));
            }
            actions();
        });
        watcher->setFuture(QtConcurrent::run([root, remember, token = state, path = service.settings.fileName()] {
            observation result;
            const archive::control job{[token] { return token->cancelled.load(); },
                                       [token](const QString &, qint64 count) { token->visited = count; }};
            result.result = measure(root, job);
            if (!result.result.ready())
                return result;
            result.change = review(path, result.result, remember, job);
            if (job.stopped() && !result.change.saved) {
                result.result = {};
                return result;
            }
            for (qsizetype index = 0; index < result.result.folders.size(); ++index) {
                const auto &name = result.result.folders.at(index).name;
                if (name != root.path)
                    result.children[QFileInfo(name).path()].append(index);
            }
            return result;
        }));
    }

    void begin(const QString &path, const QString &selected_volume = {}) {
        if (busy || pending || !available() || !QDir::isAbsolutePath(path))
            return;
        if (QDir::fromNativeSeparators(path).startsWith("//")) {
            service.notify(tr("Choose an available local folder."));
            return;
        }
        pending = true;
        actions();
        auto *check = new QFutureWatcher<selection>(this);
        connect(check, &QFutureWatcher<selection>::finished, this, [this, check, selected_volume] {
            check->deleteLater();
            const auto choice = check->result();
            pending = false;
            actions();
            if (!available() || !isVisible())
                return;
            if (!choice.root.valid() ||
                (!selected_volume.isEmpty() && (!choice.entire_volume || choice.root.volume != selected_volume))) {
                if (current.result.ready())
                    discard_unavailable();
                else
                    service.notify(tr("Choose an available local folder."));
                return;
            }
            if (choice.entire_volume &&
                !confirm(
                    this, tr("Measure this drive?"),
                    tr("Measure all accessible folders on %1, including hidden files and files excluded from search? "
                       "This can take time. Inaccessible paths will be listed separately. File contents stay unread.")
                        .arg(QDir::toNativeSeparators(choice.root.path)),
                    tr("Measure drive")))
                return;
            if (!available() || !isVisible())
                return;
            const auto remember = save->isChecked();
            reset();
            run(choice.root, remember);
        });
        check->setFuture(QtConcurrent::run([path] {
            const auto root = archive::inspect_folder(path);
            if (!root.valid())
                return selection{};
            const QStorageInfo mounted(root.path);
            if (!mounted.isReady() || !mounted.isValid() || mounted.rootPath().isEmpty())
                return selection{};
            return selection{root, normalized_path(root.path) == normalized_path(mounted.rootPath())};
        }));
    }

    void forget() {
        if (busy || pending || !available() ||
            !confirm(this, tr("Clear measurement history?"),
                     tr("Remove all saved storage measurements in this profile? Original files stay in place."),
                     tr("Clear history")) ||
            !available())
            return;
        pending = true;
        actions();
        auto *watcher = new QFutureWatcher<bool>(this);
        connect(watcher, &QFutureWatcher<bool>::finished, this, [this, watcher] {
            watcher->deleteLater();
            pending = false;
            if (watcher->result()) {
                last = {};
                current.change = {};
                if (current.result.ready())
                    show_result();
                else
                    reset();
                service.notify(tr("Measurement history cleared."));
            } else
                service.notify(tr("Could not clear measurement history."));
            actions();
        });
        watcher->setFuture(QtConcurrent::run(storage_survey::clear_history, service.settings.fileName()));
    }

protected:
    void showEvent(QShowEvent *event) override {
        QWidget::showEvent(event);
        load_drives();
    }

public:
    explicit StorageView(DesktopService &owner) : service(owner) {
        setObjectName("storage_view");
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(10);
        layout->addWidget(label(tr("Storage"), "heading"));
        auto *drive_row = new AdaptiveToolbar;
        drives->setObjectName("storage_volumes");
        drives->setAccessibleName(tr("Local drive"));
        drives->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        drives->setMinimumContentsLength(12);
        drive_row->addWidget(drives, 1);
        refresh->setObjectName("storage_refresh");
        whole->setObjectName("measure_volume");
        drive_row->addWidget(refresh);
        drive_row->addWidget(whole);
        layout->addLayout(drive_row);
        bar->setObjectName("storage_usage");
        bar->setAccessibleName(tr("Used disk space"));
        bar->setRange(0, 1000);
        bar->setTextVisible(false);
        capacity->setObjectName("storage_capacity");
        layout->addWidget(bar);
        layout->addWidget(capacity);
        settings_section(layout, tr("Measure a folder"));
        layout->addWidget(label(tr("Counts space on disk, including hidden files and items excluded from search. "
                                   "File contents stay unread. Links and inaccessible paths can leave gaps."),
                                "muted"));
        auto *path_row = new AdaptiveToolbar;
        scope->setObjectName("storage_folder");
        scope->setPlaceholderText(tr("Choose a local folder"));
        scope->setAccessibleName(scope->placeholderText());
        path_row->addWidget(scope, 1);
        choose->setObjectName("choose_storage_folder");
        start->setObjectName("measure_storage");
        stop->setObjectName("cancel_measurement");
        path_row->addWidget(choose);
        path_row->addWidget(start);
        path_row->addWidget(stop);
        layout->addLayout(path_row);
        auto *consent = new AdaptiveToolbar;
        save->setObjectName("storage_history_opt_in");
        clear->setObjectName("clear_storage_history");
        consent->addWidget(save, 1);
        consent->addWidget(clear);
        layout->addLayout(consent);
        layout->addWidget(
            label(tr("Saved measurements keep paths, sizes, timestamps and IDs for files and folders locally. "
                     "The 32 most recent measurements are retained."),
                  "muted"));
        status->setObjectName("storage_status");
        status->setTextInteractionFlags(Qt::TextSelectableByMouse);
        breakdown->setObjectName("storage_breakdown");
        status->setMinimumWidth(1);
        auto *summary_row = new QHBoxLayout;
        summary_row->addWidget(status, 1);
        cleanup->setObjectName("storage_cleanup");
        summary_row->addWidget(cleanup);
        layout->addLayout(summary_row);
        layout->addWidget(breakdown);
        tabs->setObjectName("storage_results");
        // A selected tab uses a heavier font. Give the bar the pane width so a change
        // in text metrics doesn't trigger scrollers while ample room remains.
        tabs->setDocumentMode(true);
        tabs->tabBar()->setExpanding(false);
        tabs->tabBar()->setObjectName("storage_tabs");
        folders->setObjectName("storage_folders");
        types->setObjectName("storage_types");
        growth->setObjectName("storage_growth");
        folders->setHeaderLabels({tr("Folder"), tr("Files"), tr("Space on disk")});
        types->setHeaderLabels({tr("File type"), tr("Files"), tr("Space on disk")});
        growth->setHeaderLabels({tr("Largest increases by folder"), tr("Growth")});
        for (auto *tree : {folders, types, growth}) {
            tree->setAccessibleName(tree->headerItem()->text(0));
            tree->setUniformRowHeights(true);
            tree->header()->setStretchLastSection(false);
            tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
            for (int column = 1; column < tree->columnCount(); ++column)
                tree->header()->setSectionResizeMode(column, QHeaderView::ResizeToContents);
            tree->setRootIsDecorated(tree == folders);
            tree->setTextElideMode(Qt::ElideMiddle);
        }
        tabs->addTab(folders, tr("Folders"));
        tabs->addTab(types, tr("File types"));
        auto *history = new QWidget;
        auto *details = new QVBoxLayout(history);
        details->setContentsMargins(0, 8, 0, 0);
        changes->setObjectName("storage_comparison");
        caveat->setObjectName("storage_uncertainty");
        details->addWidget(changes);
        details->addWidget(caveat);
        details->addWidget(growth, 1);
        details->addStretch();
        tabs->addTab(history, tr("Changes"));
        skips->setReadOnly(true);
        skips->setObjectName("storage_skipped");
        skips->setAccessibleName(tr("Skipped paths"));
        tabs->addTab(skips, tr("Skipped"));
        const auto scale = [this] {
            bar->setFixedHeight(appearance::scaled(service.settings, 12));
            tabs->setMinimumHeight(appearance::scaled(service.settings, 255));
            growth->setMinimumHeight(appearance::scaled(service.settings, 124));
        };
        connect(&service, &DesktopService::appearance_changed, this, scale);
        scale();
        layout->addWidget(tabs, 1);
        layout->addStretch();
        connect(drives, &QComboBox::activated, this, [this] {
            scope->clear();
            reset();
            show_capacity();
        });
        connect(refresh, &QPushButton::clicked, this, &StorageView::load_drives);
        connect(whole, &QPushButton::clicked, this, [this] {
            const int index = drives->currentIndex();
            const auto selected_volume = drives->currentData().toString();
            if (index >= 0 && !selected_volume.isEmpty()) {
                const bool remember = save->isChecked();
                scope->setText(QDir::toNativeSeparators(choices.at(index).path));
                save->setChecked(remember);
                begin(scope->text(), selected_volume);
            }
        });
        connect(scope, &QLineEdit::textChanged, this, &StorageView::reset);
        connect(choose, &QPushButton::clicked, this, [this] {
            const auto selected = QFileDialog::getExistingDirectory(
                this, tr("Measure a folder"), choices.value(drives->currentIndex()).path,
                QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
            if (!selected.isEmpty())
                scope->setText(QDir::toNativeSeparators(selected));
        });
        connect(start, &QPushButton::clicked, this, [this] { begin(scope->text()); });
        connect(scope, &QLineEdit::returnPressed, start, &QPushButton::click);
        connect(stop, &QPushButton::clicked, this, [this] {
            if (state)
                state->cancelled = true;
        });
        connect(clear, &QPushButton::clicked, this, &StorageView::forget);
        connect(cleanup, &QPushButton::clicked, this, [this] {
            const auto selected = current.result.root;
            show_storage_cleanup(service, current.result, this, [this, selected] {
                if (!busy && !pending && available() && current.result.root == selected)
                    run(selected, false, true);
            });
        });
        connect(folders, &QTreeWidget::itemExpanded, this, &StorageView::populate);
        tick.setInterval(150);
        connect(&tick, &QTimer::timeout, this, [this] {
            status->setText(state->cancelled ? tr("Cancelling…")
                                             : tr("Checked entries · %1").arg(state->visited.load()));
        });
        connect(&service, &DesktopService::profile_state_changed, this, [this] {
            if (!available() && state)
                state->cancelled = true;
            if (service.restart_required()) {
                last = {};
                reset();
            } else if (available() && isVisible() && choices.isEmpty())
                load_drives();
            actions();
        });
        reset();
    }

    ~StorageView() override {
        if (state)
            state->cancelled = true;
    }
};
}

QWidget *storage_view(DesktopService &service, QWidget *parent) {
    auto *page = new StorageView(service);
    auto *area = ui_helpers::scroll(page);
    area->setParent(parent);
    page->setAutoFillBackground(false);
    return area;
}
