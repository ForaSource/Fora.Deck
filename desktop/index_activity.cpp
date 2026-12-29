#include <algorithm>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QLineEdit>
#include <QProgressBar>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QTabWidget>
#include <QtConcurrentRun>
#include <QTreeWidget>

#include "ContentDocuments.h"
#include "ContentModels.h"
#include "ContentQueue.h"
#include "ContentVideo.h"
#include "ContentWorker.h"
#include "DesktopService.h"
#include "index_activity.h"
#include "IndexStorage.h"
#include "localization.h"
#include "UiHelpers.h"

namespace {
using namespace ui_helpers;
namespace queue = content_queue;
constexpr int page_size = 80;
QString stage(queue::task kind) {
    switch (kind) {
    case queue::task::image:
        return QCoreApplication::translate("IndexActivity", "Image");
    case queue::task::video:
        return QCoreApplication::translate("IndexActivity", "Video frames");
    case queue::task::speech:
        return QCoreApplication::translate("IndexActivity", "Speech");
    case queue::task::ocr:
        return QCoreApplication::translate("IndexActivity", "Text in images");
    case queue::task::document:
        return QCoreApplication::translate("IndexActivity", "Document");
    }
    return {};
}
}
QString index_activity::allocation(const FileManager &files) {
    if (!files.content_available())
        return {};
    const auto &current = files.processing_allocation();
    const auto reason = [&]() -> QString {
        using enum processing_budget::constraint;
        switch (current.reason) {
        case game:
            return QCoreApplication::translate("Processing", "Game running");
        case battery:
            return QCoreApplication::translate("Processing", "On battery");
        case busy:
        case overload:
            return QCoreApplication::translate("Processing", "High system load");
        case graphics_memory:
        case memory:
            return QCoreApplication::translate("Processing", "Low memory");
        case recovering:
            return QCoreApplication::translate("Processing", "Gradual recovery");
        case boost:
            return QCoreApplication::translate("Processing", "Faster this time");
        case normal:
            return QCoreApplication::translate("Processing", "Normal load");
        case idle:
            return QCoreApplication::translate("Processing", "Spare capacity");
        default:
            return QCoreApplication::translate("Processing", "Limited sensor data");
        }
    };
    if (files.background_paused() || files.content_paused() || files.analysis_progress().quota_reached)
        return files.content_status();
    if (!files.indexing_contents())
        return QCoreApplication::translate("Processing", "No analysis in progress");
    return QCoreApplication::translate("Processing", "%1 · CPU target %2% · Disk up to %3 MiB/s")
        .arg(reason())
        .arg(current.target.cpu)
        .arg(current.target.disk_mib);
}

QString index_activity::consumption(const FileManager &files) {
    if (!files.is_enabled())
        return {};
    const auto &current = files.processing_load();
    const auto value = [](double number, const QString &unit = QStringLiteral("%")) {
        return number >= 0 ? QLocale{}.toString(number, 'f', 1) + unit : QStringLiteral("—");
    };
    const auto size = [](qint64 bytes) {
        return bytes >= 0 ? QLocale{}.formattedDataSize(bytes, 1) : QStringLiteral("—");
    };
    auto result = QCoreApplication::translate("Processing", "Fora.Deck and workers · CPU %1 · RAM %2 · I/O %3")
                      .arg(value(current.own_cpu), size(current.own_ram),
                           value(current.own_io_mib, QCoreApplication::translate("Processing", " MiB/s")));
    if (!current.adapter.isEmpty() && current.gpu >= 0)
        result += '\n' + QCoreApplication::translate("Processing", "%1 · GPU %2 · Free video memory %3")
                             .arg(current.adapter, value(current.gpu), size(current.free_vram));
    return result;
}

QString index_activity::describe(const queue::job &item, bool paused) {
    using enum queue::reason;
    switch (item.cause) {
    case writer:
        return QCoreApplication::translate("IndexActivity", "Saving");
    case access:
        return QCoreApplication::translate("IndexActivity", "Check folder access");
    case decoder:
        return QCoreApplication::translate("IndexActivity", "Decoder unavailable");
    case model:
        return QCoreApplication::translate("IndexActivity", "Choose a model");
    case quota:
        return QCoreApplication::translate("IndexActivity", "Storage limit reached");
    case changed:
        return QCoreApplication::translate("IndexActivity", "File changed");
    case unreadable:
        return QCoreApplication::translate("IndexActivity", "Could not read the file");
    default:
        break;
    }
    if (paused && (item.status == queue::state::queued || item.status == queue::state::running))
        return QCoreApplication::translate("IndexActivity", "Paused");
    switch (item.status) {
    case queue::state::ready:
        return QCoreApplication::translate("IndexActivity", "Ready");
    case queue::state::running:
        return QCoreApplication::translate("IndexActivity", "Processing");
    case queue::state::queued:
        return QCoreApplication::translate("IndexActivity", "Queued");
    case queue::state::partial:
        return QCoreApplication::translate("IndexActivity", "Partly searchable");
    case queue::state::failed:
        return QCoreApplication::translate("IndexActivity", "Failed");
    case queue::state::paused:
        return QCoreApplication::translate("IndexActivity", "Paused");
    case queue::state::skipped:
        return QCoreApplication::translate("IndexActivity", "Skipped");
    case queue::state::waiting:
        return QCoreApplication::translate("IndexActivity", "Waiting");
    }
    return {};
}
namespace {
QString timestamp(qint64 ms, const QLocale &locale) {
    return ms > 0 ? locale.toString(QDateTime::fromMSecsSinceEpoch(ms), QLocale::ShortFormat)
                  : QCoreApplication::translate("IndexActivity", "Not yet");
}
struct snapshot {
    QVector<queue::job> rows;
    qint64 bytes;
    std::optional<queue::counts> paused;
};

class IndexActivity final : public QDialog {
    DesktopService &service;
    FileManager &files;
    QTimer debounce;
    QTabWidget *tabs = new QTabWidget;
    QLabel *headline = label({}, "subheading");
    QLabel *names_status = label({}, "caption");
    QLocale locale;
    QLabel *summary = label({}, "caption");
    QLabel *footprint = label({}, "caption");
    QLabel *source_detail = label({}, "caption");
    QLabel *job_detail = label({}, "caption");
    QLabel *other = label({}, "caption");
    QProgressBar *bar = new QProgressBar;
    QLabel *load_status = label({}, "caption");
    QPushButton *speed = button({}, "quiet");
    QPushButton *pause = button({});
    QPushButton *next = button(QCoreApplication::translate("IndexActivity", "Next"), "quiet");
    QPushButton *previous = button(QCoreApplication::translate("IndexActivity", "Back"), "quiet");
    QPushButton *resolve =
        button(QCoreApplication::translate("IndexActivity", "Open search settings"), "quiet", "settings");
    QPushButton *priority = button(QCoreApplication::translate("IndexActivity", "Process next"));
    QPushButton *rescan = button(QCoreApplication::translate("IndexActivity", "Check folder"), nullptr, "refresh");
    QTreeWidget *jobs = new QTreeWidget;
    QTreeWidget *folders = new QTreeWidget;
    QLineEdit *path = new QLineEdit;
    QVector<queue::job> rows;
    int offset = 0;
    quint64 generation = 0;
    bool reading = false;
    bool dirty = false;

    void schedule() {
        dirty = true;
        if (!debounce.isActive() && !reading)
            debounce.start();
    }
    static void configure(QTreeWidget *view, const QStringList &headers) {
        view->setProperty("workspace_table", true);
        view->setRootIsDecorated(false);
        view->setUniformRowHeights(true);
        view->setTextElideMode(Qt::ElideMiddle);
        view->setHeaderLabels(headers);
        view->setAccessibleName(headers.join(", "));
        view->setMinimumHeight(view->fontMetrics().height() * 5);
        view->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        view->header()->setStretchLastSection(false);
        view->header()->setSectionResizeMode(QHeaderView::Stretch);
    }
    void select_job() {
        const auto i = jobs->indexOfTopLevelItem(jobs->currentItem());
        const auto item = rows.value(i);
        path->setVisible(i >= 0);
        path->setText(QDir::toNativeSeparators(item.path));
        path->setCursorPosition(path->text().size());
        const bool retry = item.status == queue::state::failed || item.status == queue::state::skipped;
        priority->setText(retry ? QCoreApplication::translate("IndexActivity", "Retry")
                                : QCoreApplication::translate("IndexActivity", "Process next"));
        const bool dependency = item.cause == queue::reason::model || item.cause == queue::reason::decoder ||
                                item.cause == queue::reason::quota || item.cause == queue::reason::access;
        resolve->setVisible(i >= 0 && dependency);
        resolve->setEnabled(!service.profile_busy() && !service.restart_required());
        priority->setVisible(i >= 0 && !dependency &&
                             (retry || item.status == queue::state::queued || item.status == queue::state::paused));
        priority->setEnabled(i >= 0 && !service.profile_busy() && !service.restart_required() &&
                             (retry || item.status == queue::state::queued || item.status == queue::state::paused) &&
                             files.content_available());
        QString detail;
        if (i < 0)
            detail =
                files.settling_count()
                    ? QCoreApplication::translate("IndexActivity", "Waiting for writes to finish: %1")
                          .arg(files.settling_count())
                    : QCoreApplication::translate("IndexActivity", "Files appear here when their folders are checked.");
        else {
            detail = item.cause == queue::reason::writer
                         ? QCoreApplication::translate("IndexActivity", "Waiting for the file to finish saving")
                         : stage(item.kind) + " · " + jobs->currentItem()->text(1);
            if (item.done > 0) {
                const auto time = [](qint64 ms) {
                    return QStringLiteral("%1:%2:%3")
                        .arg(ms / 3600000)
                        .arg(ms / 60000 % 60, 2, 10, QChar('0'))
                        .arg(ms / 1000 % 60, 2, 10, QChar('0'));
                };
                detail += " · " + time(item.done);
                if (item.total > 0)
                    detail += " / " + time(item.total);
            }
            if (item.cause == queue::reason::decoder &&
                (item.kind == queue::task::speech || item.kind == queue::task::video))
                detail += " · " + QCoreApplication::translate("IndexActivity", "Check FFmpeg and FFprobe.");
        }
        job_detail->setText(detail);
    }
    void select_source() {
        const auto current = folders->currentItem();
        const auto root = current ? current->data(0, Qt::UserRole).toString() : QString{};
        const auto &sources = files.sources();
        const auto it = std::ranges::find(sources, root, &file_index_source::root);
        rescan->setEnabled(it != sources.end() && it->state != "unavailable" && files.is_enabled() &&
                           !files.indexing_names() && !service.profile_busy() && !service.restart_required());
        source_detail->setText(
            it == sources.end()
                ? QCoreApplication::translate("IndexActivity", "Connect a folder in File search settings.")
                : QCoreApplication::translate("IndexActivity", "Last attempt: %1\nLast complete check: %2")
                      .arg(timestamp(it->attempted, locale), timestamp(it->completed, locale)));
    }
    void update_sources() {
        const auto root = folders->currentItem() ? folders->currentItem()->data(0, Qt::UserRole).toString() : QString{};
        const QSignalBlocker block(folders);
        for (auto *item : folders->findItems("*", Qt::MatchWildcard)) {
            if (std::ranges::find(files.sources(), item->data(0, Qt::UserRole).toString(), &file_index_source::root) ==
                files.sources().end())
                delete item;
        }
        for (const auto &source : files.sources()) {
            const auto title = QDir::toNativeSeparators(source.root);
            const auto existing = folders->findItems(title, Qt::MatchExactly);
            auto *item = existing.isEmpty() ? new QTreeWidgetItem(folders) : existing.front();
            item->setText(0, title);
            item->setData(0, Qt::UserRole, source.root);
            item->setToolTip(0, title.toHtmlEscaped());
            item->setText(1, source.state == "complete" ? timestamp(source.completed, locale)
                             : source.state == "unavailable"
                                 ? QCoreApplication::translate("IndexActivity", "Drive unavailable")
                                 : QCoreApplication::translate("IndexActivity", "Incomplete"));
            if (!folders->currentItem() || source.root == root)
                folders->setCurrentItem(item);
        }
        select_source();
    }
    void summary_text(qint64 ready, qint64 reused, qint64 skipped, qint64 remaining) {
        const auto total = ready + skipped + remaining;
        bar->setVisible(files.indexing_contents() || total > 0);
        bar->setRange(0, total > 0 ? 1000 : 0);
        if (total > 0)
            bar->setValue(static_cast<int>((ready + skipped) * 1000 / total));
        summary->setText(
            QCoreApplication::translate("IndexActivity", "Ready %1 · Reused %2 · Skipped %3 · Remaining %4")
                .arg(ready)
                .arg(reused)
                .arg(skipped)
                .arg(remaining));
    }
    void update_rows(snapshot result) {
        const auto selected = rows.value(jobs->indexOfTopLevelItem(jobs->currentItem()));
        const auto scroll = jobs->verticalScrollBar()->value();
        const QSignalBlocker block(jobs);
        jobs->setUpdatesEnabled(false);
        jobs->clear();
        next->setEnabled(result.rows.size() > page_size);
        previous->setEnabled(offset > 0);
        next->setVisible(next->isEnabled() || offset);
        previous->setVisible(next->isEnabled() || offset);
        result.rows.resize(qMin<qsizetype>(result.rows.size(), page_size));
        rows = std::move(result.rows);
        if (!offset)
            for (const auto &waiting : files.settling_paths())
                rows.prepend({waiting, queue::task::document, queue::state::waiting, queue::reason::writer});
        if (result.paused && !files.indexing_contents() && !files.indexing_names() &&
            (files.content_paused() || files.background_paused())) {
            const auto &counts = *result.paused;
            summary_text(counts.ready, qMin(counts.ready, files.analysis_progress().reused), counts.skipped,
                         counts.pending + files.settling_count());
        }
        for (const auto &row : std::as_const(rows)) {
            auto *item = new QTreeWidgetItem(jobs);
            item->setText(0, QFileInfo(row.path).fileName());
            item->setToolTip(0, QDir::toNativeSeparators(row.path).toHtmlEscaped());
            item->setText(1, index_activity::describe(row, files.background_paused() || files.content_paused()));
            item->setText(2, row.cause == queue::reason::writer ? QCoreApplication::translate("IndexActivity", "File")
                                                                : stage(row.kind));
            item->setToolTip(2, item->text(2));
            item->setToolTip(1, item->text(1));
            if (!jobs->currentItem() || (row.path == selected.path && row.kind == selected.kind))
                jobs->setCurrentItem(item);
        }
        jobs->setUpdatesEnabled(true);
        jobs->verticalScrollBar()->setValue(scroll);
        footprint->setText(QCoreApplication::translate("IndexActivity", "Search indexes on disk: %1")
                               .arg(locale.formattedDataSize(result.bytes, 1, QLocale::DataSizeTraditionalFormat)));
        select_job();
    }
    void refresh_load() {
        speed->setText(files.accelerating() ? QCoreApplication::translate("Processing", "Normal speed")
                                            : QCoreApplication::translate("Processing", "Speed up this run"));
        speed->setVisible(files.indexing_contents() || files.accelerating());
        speed->setEnabled(!service.profile_busy() && !service.restart_required());
        load_status->setText(index_activity::allocation(files));
        load_status->setVisible(files.indexing_contents() && !load_status->text().isEmpty());
    }
    void refresh() {
        refresh_load();
        if (reading) {
            dirty = true;
            return;
        }
        dirty = false;
        const auto progress = files.analysis_progress();
        const auto waiting = files.settling_count();
        const auto total = progress.total + waiting;
        const auto done = qMin(total, progress.ready + progress.skipped);
        const auto remaining = qMax<qint64>(0, total - done);
        const auto active = files.indexing_contents();
        pause->setText(files.content_paused() ? QCoreApplication::translate("IndexActivity", "Resume analysis")
                                              : QCoreApplication::translate("IndexActivity", "Pause analysis"));
        pause->setEnabled(files.content_available() && !service.profile_busy() && !service.restart_required());
        names_status->setText(files.status());
        const auto settled = !active && !files.content_paused() && !files.background_paused() &&
                             files.content_available() && !progress.quota_reached && files.content_error().isEmpty() &&
                             total;
        auto heading = files.content_status();
        if (files.indexing_names() || files.moving_indexes() || !files.is_enabled())
            heading = files.status();
        else if (waiting && !active && !files.content_paused() && !files.background_paused())
            heading = QCoreApplication::translate("IndexActivity", "Waiting for writes to finish: %1").arg(waiting);
        else if (settled)
            heading = progress.skipped ? QCoreApplication::translate("IndexActivity", "Some files need attention")
                                       : QCoreApplication::translate("IndexActivity", "Analysis complete");
        headline->setText(heading);
        const bool paused = !active && !files.indexing_names() && (files.content_paused() || files.background_paused());
        if (!paused)
            summary_text(progress.ready, progress.reused, progress.skipped, remaining);
        else if (summary->text().isEmpty())
            bar->hide();
        const auto *models = files.models();
        const auto model = models->downloading()
                               ? QCoreApplication::translate("IndexActivity", "Downloading model · %1 of %2")
                                     .arg(locale.formattedDataSize(models->received()),
                                          locale.formattedDataSize(models->download_bytes()))
                           : !models->error().isEmpty()
                               ? models->error()
                               : QCoreApplication::translate("IndexActivity", "No model download in progress");
        const auto apps = service.is_discovering()
                              ? service.discovery_status().stage
                              : QCoreApplication::translate("IndexActivity", "App discovery is idle");
        other->setText(apps + " · " + model);
        update_sources();
        const auto area = files.analysis_scope();
        auto *work = new QFutureWatcher<snapshot>(this);
        reading = true;
        connect(work, &QFutureWatcherBase::finished, this, [this, work, expected = generation] {
            reading = false;
            work->deleteLater();
            if (expected == generation && !service.restart_required())
                update_rows(work->result());
            if (dirty)
                schedule();
        });
        work->setFuture(QtConcurrent::run([area, offset = offset, paused] {
            qint64 bytes = 0;
            if (index_storage::available(area.database)) {
                bytes = content_index::bytes_used(area.database);
                for (const auto *suffix : {"", "-wal", "-shm", "-journal"})
                    bytes += QFileInfo(area.database + QLatin1String(suffix)).size();
            }
            QVector<queue::job> waiting;
            // While paused, new stable names have no decoder job yet. Present only
            // approved tasks and never open a file to populate this list.
            if (!area.roots.isEmpty()) {
                for (const auto &name : area.fresh) {
                    if (!area.allows(name))
                        continue;
                    const auto ext = QFileInfo(name).suffix().toLower();
                    std::optional<queue::task> kind;
                    if (area.features.documents && content_documents::supported(ext))
                        kind = queue::task::document;
                    else if (ContentWorker::supports_image(ext) && (area.features.photos || area.features.ocr))
                        kind = area.features.photos ? queue::task::image : queue::task::ocr;
                    else if (area.features.video && content_video::supported(ext))
                        kind = queue::task::video;
                    else if (!area.features.speech_model.isEmpty())
                        kind = queue::task::speech;
                    if (kind)
                        waiting.append({name, *kind, queue::state::paused});
                }
            }
            const auto before = static_cast<int>(waiting.size());
            QVector<queue::job> jobs = offset < before ? waiting.mid(offset, page_size + 1) : QVector<queue::job>{};
            std::optional<queue::counts> totals;
            if (paused)
                totals.emplace();
            if (paused || jobs.size() <= page_size) {
                auto recorded = queue::read(area, qMax(0, offset - before), page_size + 1, totals ? &*totals : nullptr);
                recorded.removeIf([&](const auto &row) { return area.fresh.contains(row.path); });
                jobs += recorded;
            }
            if (totals)
                totals->pending += before;
            return snapshot{std::move(jobs), bytes, totals};
        }));
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (watched == jobs->viewport() && event->type() == QEvent::Resize)
            jobs->setColumnHidden(2, jobs->viewport()->width() < jobs->fontMetrics().height() * 28);
        return QDialog::eventFilter(watched, event);
    }

public:
    explicit IndexActivity(DesktopService &owner, QWidget *parent)
        : QDialog(parent), service(owner), files(*owner.files) {
        locale = QLocale(Localization::language(service.settings.value("interface/language", "system").toString()));
        setObjectName("index_activity");
        setAttribute(Qt::WA_DeleteOnClose);
        const auto title = QCoreApplication::translate("IndexActivity", "Indexing activity");
        setWindowTitle(title);
        ui_context context;
        context.settings = &service.settings;
        prepare_dialog(this, context, {720, 620}, {375, 390});
        auto *outer = new QVBoxLayout(this);
        outer->setContentsMargins(0, 0, 0, 0);
        auto *body = new QWidget;
        auto *layout = settings_layout(body, title);
        outer->addWidget(ui_helpers::scroll(body));
        layout->addWidget(headline);
        bar->setObjectName("index_activity_progress");
        bar->setAccessibleName(title);
        bar->setTextVisible(false);
        bar->setFixedHeight(appearance::scaled(service.settings, 8));
        layout->addWidget(bar);
        layout->addWidget(summary);
        auto *settings = button(QCoreApplication::translate("Fora.Deck", "Smart search"), "quiet", "settings");
        layout->addWidget(load_status);
        settings_actions(layout, {pause, speed, settings});
        connect(&files, &FileManager::processing_changed, this, &IndexActivity::refresh_load);
        connect(speed, &QPushButton::clicked, this, [this] { files.accelerate(!files.accelerating()); });
        layout->addWidget(tabs, 1);
        auto *analysis = new QWidget;
        auto *tasks = new QVBoxLayout(analysis);
        tasks->setContentsMargins(0, 8, 0, 0);
        configure(jobs, {QCoreApplication::translate("IndexActivity", "File"),
                         QCoreApplication::translate("IndexActivity", "Status"),
                         QCoreApplication::translate("IndexActivity", "Stage")});
        jobs->setObjectName("index_activity_jobs");
        tasks->addWidget(jobs, 1);
        path->setReadOnly(true);
        path->setAccessibleName(QCoreApplication::translate("IndexActivity", "File path"));
        tasks->addWidget(path);
        tasks->addWidget(job_detail);
        settings_actions(tasks, {priority, resolve, previous, next});
        tabs->addTab(analysis, QCoreApplication::translate("IndexActivity", "Queue"));
        auto *sources = new QWidget;
        auto *locations = new QVBoxLayout(sources);
        locations->setContentsMargins(0, 8, 0, 0);
        configure(folders, {QCoreApplication::translate("IndexActivity", "Folder"),
                            QCoreApplication::translate("IndexActivity", "Last complete check")});
        folders->setObjectName("index_activity_folders");
        locations->addWidget(names_status);
        locations->addWidget(folders, 1);
        locations->addWidget(source_detail);
        auto *limit = label(
            QCoreApplication::translate(
                "IndexActivity", "Some folders are checked periodically because the live watch limit was reached."),
            "caption");
        locations->addWidget(limit);
        const auto coverage = [this, limit] { limit->setVisible(files.limited_watch()); };
        connect(&files, &FileManager::status_changed, this, coverage);
        coverage();
        settings_actions(locations, {rescan});
        tabs->addTab(sources, QCoreApplication::translate("IndexActivity", "Folders"));
        layout->addWidget(footprint);
        layout->addWidget(other);
        // Keep the stage in the detail line when the table becomes too narrow for three readable columns.
        jobs->viewport()->installEventFilter(this);
        for (auto *action : findChildren<QPushButton *>())
            action->setAutoDefault(false);
        debounce.setSingleShot(true);
        debounce.setInterval(450);
        connect(&debounce, &QTimer::timeout, this, &IndexActivity::refresh);
        connect(&files, &FileManager::status_changed, this, &IndexActivity::schedule);
        connect(&files, &FileManager::index_refreshed, this, &IndexActivity::schedule);
        connect(&files, &FileManager::content_status_changed, this, &IndexActivity::schedule);
        connect(&files, &FileManager::configuration_changed, this, [this] {
            ++generation;
            offset = 0;
            jobs->clear();
            rows.clear();
            headline->clear();
            names_status->clear();
            footprint->clear();
            summary->clear();
            folders->clear();
            path->clear();
            job_detail->clear();
            source_detail->clear();
            schedule();
        });
        connect(&service, &DesktopService::profile_state_changed, this, [this] {
            if (service.restart_required())
                close();
            else
                schedule();
        });
        connect(&service, &DesktopService::discovery_changed, this, &IndexActivity::schedule);
        connect(&service, &DesktopService::discovery_progress_changed, this, &IndexActivity::schedule);
        connect(files.models(), &ContentModels::progress, this, &IndexActivity::schedule);
        connect(files.models(), &ContentModels::changed, this, &IndexActivity::schedule);
        connect(jobs, &QTreeWidget::itemSelectionChanged, this, &IndexActivity::select_job);
        connect(folders, &QTreeWidget::itemSelectionChanged, this, &IndexActivity::select_source);
        connect(pause, &QPushButton::clicked, this, [this] {
            files.pause_content(!files.content_paused());
            refresh();
        });
        connect(settings, &QPushButton::clicked, this, [this] {
            close();
            emit service.smart_search_settings_requested();
        });
        connect(resolve, &QPushButton::clicked, settings, &QPushButton::click);
        connect(priority, &QPushButton::clicked, this, [this] {
            const auto item = rows.value(jobs->indexOfTopLevelItem(jobs->currentItem()));
            if (!item.path.isEmpty()) {
                priority->setEnabled(false);
                job_detail->setText(
                    QCoreApplication::translate("IndexActivity", "Queued for the next available slot."));
                files.prioritize(item.path);
            }
        });
        connect(rescan, &QPushButton::clicked, this, [this] {
            if (auto *item = folders->currentItem())
                files.rescan_source(item->data(0, Qt::UserRole).toString());
        });
        const auto turn = [this](int step) {
            ++generation;
            offset = qMax(0, offset + step);
            previous->setEnabled(false);
            next->setEnabled(false);
            refresh();
        };
        connect(previous, &QPushButton::clicked, this, [turn] { turn(-page_size); });
        connect(next, &QPushButton::clicked, this, [turn] { turn(page_size); });
        refresh();
    }
};
}

void index_activity::open(DesktopService &service, QWidget *parent) {
    if (!parent || service.restart_required())
        return;
    if (auto *existing = parent->window()->findChild<QDialog *>("index_activity")) {
        existing->raise();
        existing->activateWindow();
        return;
    }
    auto *dialog = new IndexActivity(service, parent->window());
    dialog->open();
}

QPushButton *index_activity::action(DesktopService &service, QWidget *parent) {
    auto *show = button(QCoreApplication::translate("IndexActivity", "Indexing activity"), "quiet", "running");
    show->setObjectName("show_index_activity");
    QObject::connect(show, &QPushButton::clicked, parent,
                     [&service, parent] { index_activity::open(service, parent); });
    return show;
}
