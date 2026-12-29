#include <QFutureWatcher>
#include <QHideEvent>
#include <QListWidget>
#include <QPainterPath>
#include <QShowEvent>
#include <QStyledItemDelegate>
#include <QtConcurrentRun>

#include "Archive.h"
#include "DesktopService.h"
#include "index_activity.h"
#include "LibraryViews.h"
#include "overview.h"
#include "PluginPresentation.h"
#include "search_preview.h"
#include "storage_view.h"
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
    archive::check_summary history;
    bool connected = false;
};

enum recent_role { folder_role = Qt::UserRole, activity_role };

class RecentPreview final : public QStyledItemDelegate {
    QListWidget &files;

public:
    explicit RecentPreview(QListWidget &list) : QStyledItemDelegate(&list), files(list) {}

    QSize sizeHint(const QStyleOptionViewItem &, const QModelIndex &) const override { return files.gridSize(); }

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setRenderHint(QPainter::SmoothPixmapTransform);
        const auto theme = PluginPresentation::widget_palette(files);
        const bool selected = option.state & QStyle::State_Selected;
        const bool focused = option.state & QStyle::State_HasFocus;
        const auto ink = option.palette.color(selected ? QPalette::HighlightedText : QPalette::Text);
        const auto muted =
            selected && !theme.isEmpty()
                ? ink
                : QColor(theme.value("mutedText").toString(option.palette.color(QPalette::PlaceholderText).name()));
        const auto area = option.rect.adjusted(4, 4, -4, -4);
        if (selected) {
            auto palette = option.palette;
            if (!theme.isEmpty())
                palette.setColor(QPalette::Link, ink);
            appearance::paint_selection(*painter, area, palette, 10, focused);
        } else {
            auto fill = ink;
            fill.setAlpha(option.state & QStyle::State_MouseOver ? 24 : 11);
            painter->setPen(focused ? QPen(option.palette.color(QPalette::Link), 2) : QPen(Qt::NoPen));
            painter->setBrush(fill);
            painter->drawRoundedRect(area, 10, 10);
        }

        const int line = option.fontMetrics.height();
        const int pad = qMax(8, line / 2);
        auto body = area.adjusted(pad + 3, pad, -pad - 3, -pad);
        auto preview = body;
        if (files.flow() == QListView::LeftToRight) {
            preview.setBottom(body.bottom() - line * 3 - pad);
            body.setTop(preview.bottom() + pad + 1);
        } else {
            preview.setWidth(body.height());
            body.setLeft(preview.right() + pad + 1);
        }
        const auto icon = index.data(Qt::DecorationRole).value<QIcon>();
        const auto image = icon.pixmap(QSize(128, 128));
        if (!image.isNull()) {
            QRect target(QPoint(), image.size().scaled(preview.size(), Qt::KeepAspectRatio));
            target.moveCenter(preview.center());
            painter->save();
            QPainterPath clip;
            clip.addRoundedRect(target, 6, 6);
            painter->setClipPath(clip, Qt::IntersectClip);
            painter->drawPixmap(target, image);
            painter->restore();
        }

        auto font = option.font;
        font.setWeight(QFont::Medium);
        painter->setFont(font);
        painter->setPen(ink);
        body.setHeight(line);
        painter->drawText(body, Qt::AlignVCenter,
                          painter->fontMetrics().elidedText(index.data().toString(), Qt::ElideMiddle, body.width()));
        font.setWeight(QFont::Normal);
        font.setPixelSize(qMax(12, option.font.pixelSize() * 6 / 7));
        painter->setFont(font);
        painter->setPen(muted);
        for (const auto role : {folder_role, activity_role}) {
            body.translate(0, line);
            painter->drawText(
                body, Qt::AlignVCenter,
                painter->fontMetrics().elidedText(index.data(role).toString(), Qt::ElideMiddle, body.width()));
        }
        painter->restore();
    }
};

class RecentFiles final : public QListWidget {
public:
    RecentFiles() {
        setItemDelegate(new RecentPreview(*this));
        setViewMode(QListView::IconMode);
        setMovement(QListView::Static);
        setResizeMode(QListView::Adjust);
        setWrapping(false);
        setUniformItemSizes(true);
        setMouseTracking(true);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    }

    void arrange() {
        if (count() == 0)
            return;
        // The page owns scrolling. Switch to a vertical list when the previews no longer fit in one row.
        const int line = fontMetrics().height();
        const int width = viewport()->width();
        const bool horizontal = width / count() >= line * 10;
        const int height = horizontal ? line * 11 + 16 : line * 4 + 8;
        setFlow(horizontal ? QListView::LeftToRight : QListView::TopToBottom);
        setGridSize({horizontal ? qMin(width / count(), line * 15) : width, height});
        setFixedHeight((horizontal ? height : height * count()) + frameWidth() * 2);
    }

protected:
    void resizeEvent(QResizeEvent *event) override {
        QListWidget::resizeEvent(event);
        arrange();
    }
};

class Overview final : public QWidget {
    Q_DECLARE_TR_FUNCTIONS(Overview)
    DesktopService &service;
    QWidget *recent = new QWidget;
    RecentFiles *files = new RecentFiles;
    QVector<search_entry> matches;
    QWidget *storage = new QWidget;
    AdaptiveToolbar *capacity = new AdaptiveToolbar;
    QLabel *changes = label({}, "muted");
    QWidget *archives = new QWidget;
    QLabel *checks = label({});
    QTimer verify{this};
    QTimer update_files{this};
    quint64 visit = 0;
    std::shared_ptr<std::atomic<quint64>> generation = std::make_shared<std::atomic<quint64>>(0);

    void fit_drives() {
        if (!capacity->count())
            return;
        const int room = qMin(width(), appearance::scaled(service.settings, 1250));
        const int gap = capacity->spacing();
        const int card_width = capacity->itemAt(0)->widget()->sizeHint().width();
        const int columns = qBound(1, (room + gap) / (card_width + gap), capacity->count());
        // Keep the last row aligned even when it contains a single drive.
        const int limit = qMin(appearance::scaled(service.settings, 540), (room + gap) / columns - gap);
        for (int i = 0; i < capacity->count(); ++i)
            capacity->itemAt(i)->widget()->setMaximumWidth(limit);
    }

    QVBoxLayout *section(QWidget *container, const QString &title, const QString &action, const QString &destination) {
        auto *layout = new QVBoxLayout(container);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(8);
        auto *row = new AdaptiveToolbar;
        row->addWidget(label(title, "subheading"), 1);
        auto *navigate = button(action, "quiet", "chevron_right");
        navigate->setLayoutDirection(Qt::RightToLeft);
        navigate->setObjectName("overview_" + destination);
        connect(navigate, &QPushButton::clicked, this,
                [this, destination] { service.navigate_from_ui(destination, this); });
        row->addWidget(navigate);
        layout->addLayout(row);
        container->hide();
        return layout;
    }

    void refresh_previews() {
        if (!recent->isVisible())
            return;
        for (int i = 0; i < files->count(); ++i) {
            const auto &entry = matches.at(i);
            const auto icon = entry.reveal_only()
                                  ? appearance::icon("file")
                                  : service.model.file_icon(entry.path, entry.modified, entry.size, entry.revision);
            auto *item = files->item(i);
            if (item->icon().cacheKey() != icon.cacheKey())
                item->setIcon(icon);
        }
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
                const auto previous = matches.value(files->currentRow()).path;
                files->clear();
                matches.clear();
                for (const auto &match : results) {
                    if (!match.available)
                        continue;
                    const auto entry = search_results::file_entry(match);
                    matches.append(entry);
                    const QFileInfo info(entry.path);
                    const auto folder = QDir::toNativeSeparators(info.absolutePath());
                    const auto stamp = when(QDateTime::fromMSecsSinceEpoch(match.recent_ms));
                    auto *row = new QListWidgetItem(info.fileName(), files);
                    row->setData(folder_role, QDir(folder).dirName());
                    row->setData(activity_role, stamp);
                    row->setData(Qt::AccessibleDescriptionRole, folder + " · " + stamp);
                    row->setToolTip(QDir::toNativeSeparators(entry.path).toHtmlEscaped());
                    if (entry.path == previous)
                        files->setCurrentItem(row);
                }
                if (!files->currentItem() && !matches.isEmpty())
                    files->setCurrentRow(0);
                recent->setVisible(!matches.isEmpty());
                files->arrange();
                service.model.retry_file_icons();
                refresh_previews();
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
            while (auto *item = capacity->takeAt(0)) {
                delete item->widget();
                delete item;
            }
            for (const auto &drive : data.volumes) {
                if (drive.total <= 0)
                    continue;
                auto *card = storage_volume_card(service, drive, storage);
                capacity->addWidget(card, 1);
            }
            fit_drives();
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
            storage->setVisible(capacity->count() || last.measured.isValid());
        });
        work->setFuture(QtConcurrent::run([settings] {
            return inventory{storage_survey::latest(QSettings(settings, QSettings::IniFormat)),
                             storage_survey::volumes()};
        }));
    }

    void check_drives() {
        // Only check the identities of previously selected directories. Never re-read their files here.
        QVector<protection> folders;
        if (!service.restart_required())
            for (auto &summary : archive::last_checks(service.settings))
                folders.append({std::move(summary)});
        if (folders.isEmpty()) {
            verify.stop();
            checks->clear();
            archives->hide();
            return;
        }
        auto *work = new QFutureWatcher<QVector<protection>>(this);
        connect(work, &QFutureWatcherBase::finished, this, [this, work, expected = visit] {
            work->deleteLater();
            if (expected != visit || service.restart_required())
                return;
            QStringList statuses;
            const auto result = work->result();
            bool another_check = false;
            for (const auto &folder : result) {
                const auto &last = folder.history;
                auto text = QDir::toNativeSeparators(last.source.path) + " · ";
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
    void resizeEvent(QResizeEvent *event) override {
        QWidget::resizeEvent(event);
        fit_drives();
    }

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
        auto *page = new QHBoxLayout(this);
        page->setContentsMargins(0, 0, 0, 0);
        page->setSpacing(0);
        auto *content = new QWidget;
        page->addWidget(content);
        const auto fit = [this, content] {
            content->setMaximumWidth(appearance::scaled(service.settings, 1250));
            fit_drives();
            files->arrange();
            refresh_previews();
        };
        fit();
        connect(&owner, &DesktopService::appearance_changed, this, fit);
        auto *body = settings_layout(content, tr("Overview"));
        body->setContentsMargins(0, 0, 0, 0);
        body->setSpacing(16);
        auto *info = section(storage, tr("Disk space"), tr("All drives"), "storage");
        changes->setObjectName("overview_growth");
        for (auto *value : {changes, checks})
            value->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        capacity->setSpacing(12);
        info->addLayout(capacity);
        info->addWidget(label(tr("Select a drive to see which folders use the most space."), "caption"));
        info->addWidget(changes);
        body->addWidget(storage);
        auto *top =
            section(recent, tr("Recent files"), QCoreApplication::translate("Fora.Deck", "Smart folders"), "organizer");
        files->setObjectName("overview_recent");
        files->setAccessibleName(tr("Recent files"));
        connect(&owner.model, &LibraryModel::icon_ready, this, &Overview::refresh_previews);
        top->addWidget(files);
        auto *preview = button(tr("Preview"), "quiet", "image");
        auto *add = button(tr("Add to attachments"), "quiet", "copy");
        add->setObjectName("overview_attach");
        auto *activity = index_activity::action(service, this);
        settings_actions(top, {preview, add, activity});
        const auto current = [this] { return matches.value(files->currentRow()); };
        connect(files, &QListWidget::currentRowChanged, this, [preview, add, current] {
            const auto item = current();
            preview->setText(item.reveal_only() ? QCoreApplication::translate("Fora.Deck", "Show in folder")
                                                : QCoreApplication::translate("Overview", "Preview"));
            const QString icon = item.reveal_only() ? "folder" : "image";
            preview->setProperty("appearance_icon", icon);
            preview->setIcon(appearance::icon(icon));
            add->setVisible(!item.reveal_only());
        });
        const auto inspect = [this, current] {
            const auto item = current();
            if (item.reveal_only())
                search_results::reveal_name(service, item);
            else if (!item.path.isEmpty())
                search_preview::open(service, item, this);
        };
        connect(files, &QListWidget::itemActivated, this, inspect);
        connect(preview, &QPushButton::clicked, this, inspect);
        connect(add, &QPushButton::clicked, this, [this, current] {
            const auto item = current();
            if (item.is_file() && !item.path.isEmpty())
                search_preview::attach(service, item);
        });
        body->addWidget(recent);
        auto *safety = section(archives, tr("Important folders"), tr("Backup and restore"), "archive");
        checks->setObjectName("overview_copies");
        safety->addWidget(checks);
        body->addWidget(archives);
        auto *quick = new AdaptiveToolbar;
        quick->setSpacing(12);
        const auto shortcut = [this, quick](const QString &destination, const QString &name, const QString &hint,
                                            const QString &icon) {
            auto *item = task_button(service.settings, name, hint, icon);
            item->setObjectName("overview_go_" + destination);
            connect(item, &QPushButton::clicked, this,
                    [this, destination] { service.navigate_from_ui(destination, this); });
            quick->addWidget(item, 1);
        };
        body->addWidget(label(tr("Quick access"), "subheading"));
        shortcut("files", tr("Saved files"), tr("Keep your most used files in one place."), "saved_file");
        shortcut("workspaces", QCoreApplication::translate("Workspaces", "Workspaces"),
                 QCoreApplication::translate("Overview", "Open apps and files together."), "workspaces");
        shortcut("archive", tr("Backups"), tr("Compare folders or restore a copy."), "archive");
        body->addLayout(quick);
        body->addStretch(1);
        verify.setInterval(3000);
        verify.setSingleShot(true);
        connect(&verify, &QTimer::timeout, this, &Overview::check_drives);
        connect(&owner, &DesktopService::profile_state_changed, this, [this] {
            if (service.restart_required())
                check_drives();
        });
        update_files.setInterval(150);
        update_files.setSingleShot(true);
        connect(&update_files, &QTimer::timeout, this, &Overview::list_files);
        const auto refresh = [this] {
            if (isVisible())
                update_files.start();
        };
        connect(owner.files, &FileManager::changed, this, [this, refresh] {
            // A scope edit or a hidden recent folder must withdraw previews before the next query completes.
            ++*generation;
            recent->hide();
            files->clear();
            matches.clear();
            refresh();
        });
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
    return area;
}
