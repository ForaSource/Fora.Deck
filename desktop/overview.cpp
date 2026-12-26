#include <QFutureWatcher>
#include <QHeaderView>
#include <QHideEvent>
#include <QScrollBar>
#include <QShowEvent>
#include <QtConcurrentRun>
#include <QTreeWidget>

#include "Archive.h"
#include "DesktopService.h"
#include "overview.h"
#include "search_preview.h"
#include "StorageSurvey.h"
#include "UiHelpers.h"

namespace {
using namespace ui_helpers;

QString when(const QDateTime &date) {
    return QLocale{}.toString(date.toLocalTime(), QLocale::ShortFormat);
}

struct inventory {
    storage_survey::summary last;
    QVector<storage_survey::volume> volumes;
};

struct protection {
    QString path;
    archive::check_summary history;
    bool connected = false;
};

class Overview final : public QWidget {
    Q_DECLARE_TR_FUNCTIONS(Overview)
    DesktopService &service;
    QWidget *recent = new QWidget;
    QTreeWidget *files = new QTreeWidget;
    QVector<search_entry> matches;
    QWidget *storage = new QWidget;
    QLabel *capacity = label({});
    QLabel *changes = label({}, "muted");
    QWidget *archives = new QWidget;
    QLabel *checks = label({});
    QTimer verify{this};
    QTimer update_files{this};
    quint64 visit = 0;
    std::shared_ptr<std::atomic<quint64>> generation = std::make_shared<std::atomic<quint64>>(0);

    QVBoxLayout *section(QWidget *container, const QString &title, const QString &action, const QString &destination) {
        auto *layout = new QVBoxLayout(container);
        layout->setContentsMargins(0, 0, 0, 0);
        auto *row = new AdaptiveToolbar;
        row->addWidget(label(title, "subheading"), 1);
        auto *navigate = button(action, "quiet", "external");
        navigate->setObjectName("overview_" + destination);
        connect(navigate, &QPushButton::clicked, this, [this, destination] { service.navigate(destination); });
        row->addWidget(navigate);
        layout->addLayout(row);
        container->hide();
        return layout;
    }

    void list_files() {
        const auto request = ++*generation;
        if (!isVisible() || !service.files->is_enabled()) {
            recent->hide();
            files->clear();
            matches.clear();
            return;
        }
        service.files->search(
            {}, request, this,
            [this, request](quint64, const QVector<file_match> &results) {
                if (request != generation->load() || !isVisible())
                    return;
                const auto previous = matches.value(files->indexOfTopLevelItem(files->currentItem())).path;
                files->clear();
                matches.clear();
                for (const auto &match : results) {
                    if (!match.available)
                        continue;
                    const auto entry = search_results::file_entry(match);
                    matches.append(entry);
                    const QFileInfo info(entry.path);
                    const auto folder = QDir::toNativeSeparators(info.absolutePath());
                    auto *row = new QTreeWidgetItem(files, {info.fileName(), QDir(folder).dirName(),
                                                            when(QDateTime::fromMSecsSinceEpoch(match.recent_ms))});
                    row->setToolTip(0, QDir::toNativeSeparators(entry.path).toHtmlEscaped());
                    row->setToolTip(1, folder.toHtmlEscaped());
                    if (entry.path == previous)
                        files->setCurrentItem(row);
                }
                if (!files->currentItem() && !matches.isEmpty())
                    files->setCurrentItem(files->topLevelItem(0));
                recent->setVisible(!matches.isEmpty());
                files->setFixedHeight(
                    files->header()->sizeHint().height() +
                    (qMax(files->fontMetrics().height() + 8, files->sizeHintForRow(0)) * files->topLevelItemCount()) +
                    files->horizontalScrollBar()->sizeHint().height() + 8);
            },
            generation, service.catalog().file_usage, {}, false, 5, 0, file_search_target::recent);
    }

    void show_storage() {
        const auto settings = service.settings.fileName();
        auto *work = new QFutureWatcher<inventory>(this);
        connect(work, &QFutureWatcherBase::finished, this, [this, work, expected = visit] {
            work->deleteLater();
            if (expected != visit)
                return;
            const auto data = work->result();
            QStringList drives;
            for (const auto &drive : data.volumes) {
                if (drive.total <= 0)
                    continue;
                drives.append(tr("%1 · %2 free of %3")
                                  .arg(QDir::toNativeSeparators(drive.path), QLocale{}.formattedDataSize(drive.free),
                                       QLocale{}.formattedDataSize(drive.total)));
                if (drives.size() == 3)
                    break;
            }
            capacity->setText(drives.join('\n'));
            capacity->setVisible(!drives.isEmpty());
            const auto &last = data.last;
            changes->setVisible(last.measured.isValid());
            if (last.measured.isValid()) {
                QStringList details{tr("Measured %1 · %2 · %3")
                                        .arg(when(last.measured), QDir::toNativeSeparators(last.root),
                                             QLocale{}.formattedDataSize(last.allocated))};
                for (const auto &[path, size] : last.growth)
                    details.append(
                        tr("+%1 · %2").arg(QLocale{}.formattedDataSize(size), QDir::toNativeSeparators(path)));
                if (last.skipped_count)
                    details.append(tr("Skipped during measurement · %1").arg(last.skipped_count));
                changes->setText(details.join('\n'));
            }
            storage->setVisible(!drives.isEmpty() || last.measured.isValid());
        });
        work->setFuture(QtConcurrent::run([settings] {
            return inventory{storage_survey::latest(QSettings(settings, QSettings::IniFormat)),
                             storage_survey::volumes()};
        }));
    }

    void check_drives() {
        // Only check the identities of previously selected directories. Never re-read their files here.
        QVector<protection> folders;
        for (const auto &path : archive::important_folders(service.settings)) {
            auto summary = archive::last_check(service.settings, path);
            summary.records.clear();
            folders.append({path, summary});
        }
        if (folders.isEmpty()) {
            archives->hide();
            return;
        }
        auto *work = new QFutureWatcher<QVector<protection>>(this);
        connect(work, &QFutureWatcherBase::finished, this, [this, work, expected = visit] {
            work->deleteLater();
            if (expected != visit)
                return;
            QStringList statuses;
            const auto result = work->result();
            bool another_check = false;
            for (const auto &folder : result) {
                auto text = QDir::toNativeSeparators(folder.path) + " · ";
                const auto &last = folder.history;
                another_check |= last.checked.isValid();
                if (!last.checked.isValid())
                    text += tr("No comparison yet");
                else if (!folder.connected)
                    text += tr("Not checked · source or archive unavailable");
                else {
                    text += tr("Last check %1").arg(when(last.checked));
                    text += "\n" + tr("Exact copies %1 · Single files %2 · Changed %3 · Unchecked %4")
                                       .arg(last.verified)
                                       .arg(last.single)
                                       .arg(last.changed)
                                       .arg(last.unchecked);
                    if (last.partial || last.limited)
                        text += " · " + tr("Partial check");
                    if (last.drives == archive::placement::same_drive || last.drives == archive::placement::same_volume)
                        text += " · " + tr("Same drive");
                    else if (last.drives == archive::placement::unknown)
                        text += " · " + tr("Drive independence unknown");
                }
                statuses.append(text);
            }
            checks->setText(statuses.join("\n\n"));
            archives->show();
            if (another_check)
                verify.start();
        });
        work->setFuture(QtConcurrent::run([folders = std::move(folders)]() mutable {
            for (auto &entry : folders)
                if (entry.history.checked.isValid())
                    entry.connected =
                        archive::available(entry.history.target) && archive::available(entry.history.source);
            return folders;
        }));
    }

protected:
    void showEvent(QShowEvent *event) override {
        QWidget::showEvent(event);
        ++visit;
        list_files();
        show_storage();
        check_drives();
    }

    void hideEvent(QHideEvent *event) override {
        ++visit;
        ++*generation;
        verify.stop();
        update_files.stop();
        recent->hide();
        storage->hide();
        archives->hide();
        QWidget::hideEvent(event);
    }

public:
    explicit Overview(DesktopService &owner) : service(owner) {
        setObjectName("overview_page");
        auto *body = settings_layout(this, tr("Overview"));
        body->setContentsMargins(0, 0, 0, 0);
        body->setSpacing(14);
        auto *top = section(recent, tr("Recent files"), tr("Organizer"), "organizer");
        files->setObjectName("overview_recent");
        files->setProperty("workspace_table", true);
        files->setAccessibleName(tr("Recent files"));
        files->setRootIsDecorated(false);
        files->setHeaderLabels({tr("Name"), tr("Folder"), tr("Last activity")});
        files->setHorizontalScrollMode(QAbstractItemView::ScrollPerPixel);
        files->header()->setMinimumSectionSize(appearance::scaled(service.settings, 160));
        files->header()->setStretchLastSection(false);
        files->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        files->header()->setSectionResizeMode(1, QHeaderView::Interactive);
        files->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
        files->setTextElideMode(Qt::ElideMiddle);
        top->addWidget(files);
        auto *preview = button(tr("Preview"), "quiet", "image");
        auto *add = button(tr("Add to attachments"), "quiet", "copy");
        add->setObjectName("overview_attach");
        settings_actions(top, {preview, add});
        const auto current = [this] { return matches.value(files->indexOfTopLevelItem(files->currentItem())); };
        const auto inspect = [this, current] {
            const auto item = current();
            if (!item.path.isEmpty())
                search_preview::open(service, item, this);
        };
        connect(files, &QTreeWidget::itemActivated, this, inspect);
        connect(preview, &QPushButton::clicked, this, inspect);
        connect(add, &QPushButton::clicked, this, [this, current] {
            const auto item = current();
            if (!item.path.isEmpty())
                search_preview::attach(service, item);
        });
        body->addWidget(recent);
        auto *info = section(storage, tr("Disk space"), tr("Storage"), "storage");
        changes->setObjectName("overview_growth");
        for (auto *value : {capacity, changes, checks})
            value->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        info->addWidget(capacity);
        info->addWidget(changes);
        body->addWidget(storage);
        auto *safety = section(archives, tr("Important folders"), tr("Archives"), "archive");
        checks->setObjectName("overview_copies");
        safety->addWidget(checks);
        body->addWidget(archives);
        body->addStretch();
        verify.setInterval(3000);
        verify.setSingleShot(true);
        connect(&verify, &QTimer::timeout, this, &Overview::check_drives);
        update_files.setInterval(150);
        update_files.setSingleShot(true);
        connect(&update_files, &QTimer::timeout, this, &Overview::list_files);
        const auto refresh = [this] {
            if (isVisible())
                update_files.start();
        };
        connect(owner.files, &FileManager::changed, this, refresh);
        connect(owner.files, &FileManager::configuration_changed, this, &Overview::list_files);
        connect(owner.files, &FileManager::index_refreshed, this, refresh);
        connect(&owner, &DesktopService::catalog_changed, this, refresh);
    }

    ~Overview() override { ++*generation; }
};
}

QWidget *overview(DesktopService &service, QWidget *parent) {
    auto *page = new Overview(service);
    auto *area = ui_helpers::scroll(page);
    area->setParent(parent);
    page->setAutoFillBackground(false);
    return area;
}
