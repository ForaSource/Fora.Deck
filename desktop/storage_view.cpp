#include <atomic>
#include <memory>
#include <QCheckBox>
#include <QComboBox>
#include <QFileDialog>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QSettings>
#include <QShowEvent>
#include <QStorageInfo>
#include <QStyledItemDelegate>
#include <QTabBar>
#include <QTabWidget>
#include <QtConcurrentRun>
#include <QTimer>
#include <QTreeWidget>
#include <utility>

#include "DesktopService.h"
#include "PathHelpers.h"
#include "PluginPresentation.h"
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

QString drive_name(const volume &drive) {
    auto path = QDir::toNativeSeparators(drive.path);
#ifdef Q_OS_WIN
    if (path.size() == 3 && path[1] == ':')
        path = path.toUpper();
#endif
    if (drive.label.isEmpty() || normalized_path(drive.label) == normalized_path(drive.path))
        return path;
    return path + " · " + drive.label;
}

QString percent(qint64 part, qint64 total) {
    if (total <= 0)
        return QStringLiteral("—");
    const int value = qRound(100.0 * double(part) / double(total));
    if (part > 0 && value == 0)
        return QStringLiteral("<1%");
    if (part < total && value == 100)
        return QStringLiteral(">99%");
    return QLocale{}.toString(value) + '%';
}

class DriveCard final : public QAbstractButton {
    Q_DECLARE_TR_FUNCTIONS(StorageView)
    DesktopService &service;
    volume drive;

public:
    DriveCard(DesktopService &owner, QWidget *parent) : QAbstractButton(parent), service(owner) {
        setProperty("plugin_painted_control", true);
        setFocusPolicy(Qt::StrongFocus);
        setCursor(Qt::PointingHandCursor);
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
        connect(&owner, &DesktopService::appearance_changed, this, [this] { updateGeometry(); });
    }

    QSize sizeHint() const override {
        return {appearance::scaled(service.settings, 328), appearance::scaled(service.settings, 132)};
    }
    QSize minimumSizeHint() const override { return {appearance::scaled(service.settings, 275), sizeHint().height()}; }

    void display(const volume &data, const QString &action) {
        drive = data;
        const auto used = drive.total - drive.free;
        auto description = tr("%1 used · %2 free · %3 total").arg(bytes(used), bytes(drive.free), bytes(drive.total));
        if (drive.available >= 0 && drive.available < drive.free)
            description += " · " + tr("%1 available to this account").arg(bytes(drive.available));
        setText(drive_name(data));
        setShortcut({});
        setAccessibleName(text() + " · " + action);
        setAccessibleDescription(description);
        setToolTip((text() + '\n' + description + '\n' + action).toHtmlEscaped());
        update();
    }

protected:
    bool event(QEvent *event) override {
        if (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress) {
            const auto *key = static_cast<QKeyEvent *>(event);
            if (!(key->modifiers() & ~Qt::KeypadModifier) &&
                (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter)) {
                if (event->type() == QEvent::KeyPress && !key->isAutoRepeat())
                    click();
                event->accept();
                return true;
            }
        }
        return QAbstractButton::event(event);
    }

    void paintEvent(QPaintEvent *) override {
        if (drive.total <= 0)
            return;
        const auto theme = PluginPresentation::widget_palette(*this);
        const auto color = [&](const char *name, QPalette::ColorRole role) {
            return QColor(theme.value(name).toString(palette().color(role).name()));
        };
        const auto ink = color("text", QPalette::Text);
        const auto muted = color("mutedText", QPalette::PlaceholderText);
        const auto accent = color("accent", QPalette::Link);
        const auto free_color = QColor(ink.lightness() > 128 ? "#63C9BE" : "#097975");
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        auto surface = ink;
        surface.setAlpha(isDown() ? 28 : underMouse() && isEnabled() ? 20 : 10);
        painter.setBrush(surface);
        painter.setPen(hasFocus() ? QPen(accent, 2) : QPen(Qt::NoPen));
        painter.drawRoundedRect(QRectF(rect()).adjusted(1, 1, -1, -1), 12, 12);

        const auto used = drive.total - drive.free;
        const int pad = height() / 9;
        const int diameter = qMin(height() - 2 * pad, width() / 3);
        const qreal stroke = diameter * 0.13;
        const auto disk = QRectF(pad, (height() - diameter) / 2.0, diameter, diameter);
        const auto ring = disk.adjusted(stroke / 2, stroke / 2, -stroke / 2, -stroke / 2);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(free_color, stroke));
        painter.drawEllipse(ring);
        painter.setPen(QPen(accent, stroke, Qt::SolidLine, Qt::FlatCap));
        painter.drawArc(ring, 90 * 16, -qRound(360.0 * 16 * double(used) / double(drive.total)));
        auto bold = font();
        bold.setWeight(QFont::DemiBold);
        bold.setPixelSize(diameter / 5);
        painter.setFont(bold);
        painter.setPen(ink);
        painter.drawText(disk, Qt::AlignCenter, percent(used, drive.total));

        const int x = diameter + pad * 2;
        const int width_left = width() - x - pad;
        const int line = (height() - 2 * pad) / 4;
        bold.setPixelSize(height() / 8);
        painter.setFont(bold);
        painter.drawText(QRect(x, pad, width_left - line, line), Qt::AlignVCenter,
                         painter.fontMetrics().elidedText(text(), Qt::ElideMiddle, width_left - line));
        appearance::icon("chevron_right", muted).paint(&painter, width() - pad - line, pad, line, line);
        const auto legend = [&](int row, const QColor &marker, const QString &name, qint64 size) {
            const int y = pad + row * line;
            painter.setPen(Qt::NoPen);
            painter.setBrush(marker);
            painter.drawEllipse(QPointF(x + pad / 4.0, y + line / 2.0), pad / 4.0, pad / 4.0);
            painter.setFont(font());
            const auto amount = locale().formattedDataSize(size, 1);
            const auto space = width_left - pad - painter.fontMetrics().horizontalAdvance(amount) - 4;
            painter.setPen(muted);
            painter.drawText(QRect(x + pad, y, space, line), Qt::AlignVCenter,
                             painter.fontMetrics().elidedText(name, Qt::ElideRight, space));
            painter.setPen(ink);
            painter.drawText(QRect(x, y, width_left, line), Qt::AlignVCenter | Qt::AlignRight, amount);
        };
        legend(1, accent, tr("Used"), used);
        legend(2, free_color, tr("Free"), drive.free);
        legend(3, Qt::transparent, tr("Total"), drive.total);
    }
};

class ShareDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        QStyledItemDelegate::paint(painter, option, index);
        const auto value = index.data(Qt::UserRole);
        if (!value.isValid())
            return;
        const int label = option.fontMetrics.horizontalAdvance(QStringLiteral(">99%")) + 20;
        const auto height = qMax(4, option.fontMetrics.height() / 3);
        QRectF bar(option.rect.left() + 10, option.rect.center().y() - height / 2.0, option.rect.width() - label - 10,
                   height);
        if (bar.width() <= 0)
            return;
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setPen(Qt::NoPen);
        auto track = option.palette.color(QPalette::Text);
        track.setAlpha(32);
        painter->setBrush(track);
        painter->drawRoundedRect(bar, height / 2.0, height / 2.0);
        bar.setWidth(bar.width() * value.toDouble());
        painter->setBrush(option.palette.brush(QPalette::Link));
        painter->drawRoundedRect(bar, height / 2.0, height / 2.0);
        painter->restore();
    }
};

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
    struct level {
        QVector<qsizetype> indices;
        qint64 allocated = 0;
        qint64 files = 0;
    };
    QHash<QString, level> children;
    qsizetype root_index = -1;
};

struct progress {
    std::atomic_bool cancelled{false};
    std::atomic<qint64> visited{0};
};

class StorageView final : public QWidget {
    Q_DECLARE_TR_FUNCTIONS(StorageView)
    DesktopService &service;
    QVBoxLayout *column = new QVBoxLayout(this);
    QComboBox *drives = new QComboBox;
    QPushButton *refresh = button(tr("Refresh"), "quiet", "refresh");
    QPushButton *whole = button(tr("Measure drive…"), "primary");
    DriveCard *chart = new DriveCard(service, this);
    QBoxLayout *header = new QBoxLayout(QBoxLayout::TopToBottom);
    QLabel *capacity = label({}, "muted");
    QLineEdit *scope = new QLineEdit;
    QPushButton *choose = button(tr("Browse…"), "quiet", "folder");
    QPushButton *start = button(tr("Measure"));
    QPushButton *stop = button(tr("Cancel"));
    QCheckBox *save = new QCheckBox(tr("Save this measurement for comparison"));
    QPushButton *clear = button(tr("Clear history"), "quiet");
    QPushButton *cleanup = button(tr("Review files"), "quiet");
    QLabel *status = label({});
    QLabel *breakdown = label({}, "muted");
    QTabWidget *tabs = new QTabWidget;
    QTreeWidget *folders = new QTreeWidget;
    QPushButton *up = button(tr("Up"), "quiet", "chevron_up");
    QLabel *location = label({}, "muted");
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
    QString requested_device;
    bool loading_drives = false;
    bool pending = false;
    bool busy = false;

    bool available() const {
        return !service.profile_busy() && !service.restart_required() &&
               !service.settings.property("profile_locked").toBool() && service.settings.status() == QSettings::NoError;
    }

    QString history_warning() const {
        if (last.history_unavailable)
            return tr("Measurement history is unavailable. Check the profile folder and try again.");
        if (last.incompatible_history.valid())
            return QCoreApplication::translate("Fora.Deck", "Measurement history needs recovery.");
        return {};
    }

    void actions() {
        const bool ready = !busy && !pending && available();
        drives->setEnabled(ready && !choices.isEmpty());
        refresh->setEnabled(ready);
        whole->setEnabled(ready && drives->currentIndex() >= 0);
        chart->setEnabled(whole->isEnabled());
        choose->setEnabled(ready);
        scope->setEnabled(ready);
        save->setEnabled(ready);
        clear->setEnabled(ready);
        clear->setVisible(last.measured.isValid() || last.incompatible_history.valid());
        clear->setText(last.incompatible_history.valid() ? tr("Recover history") : tr("Clear history"));
        start->setVisible(!busy);
        start->setEnabled(ready && QDir::isAbsolutePath(scope->text()));
        stop->setVisible(busy);
        cleanup->setVisible(current.result.ready() && !current.result.files.isEmpty());
        cleanup->setEnabled(ready && current.result.ready() && !current.result.limited);
    }

    void reset() {
        current = {};
        tabs->hide();
        column->setStretch(column->count() - 1, 1);
        breakdown->hide();
        folders->clear();
        types->clear();
        growth->clear();
        skips->clear();
        save->setChecked(false);
        if (const auto warning = history_warning(); !warning.isEmpty())
            status->setText(warning);
        else
            status->setText(
                last.measured.isValid()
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
        chart->setVisible(row >= 0);
        capacity->setVisible(drives->count() == 0);
        if (row < 0) {
            capacity->setText(tr("No local drive is available."));
            return;
        }
        const auto &drive = choices.at(row);
        chart->display(drive, whole->text());
        if (drive.available >= 0 && drive.available < drive.free) {
            capacity->setText(tr("%1 available to this account").arg(bytes(drive.available)));
            capacity->show();
        }
    }

    void load_drives() {
        if (pending || busy || !available())
            return;
        loading_drives = true;
        pending = true;
        actions();
        auto *watcher = new QFutureWatcher<inventory>(this);
        connect(watcher, &QFutureWatcher<inventory>::finished, this, [this, watcher] {
            watcher->deleteLater();
            pending = false;
            loading_drives = false;
            const auto requested = std::exchange(requested_device, {});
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
                for (const auto &drive : std::as_const(choices))
                    drives->addItem(drive_name(drive), drive.device);
                drives->setCurrentIndex(requested.isEmpty() ? qMax(0, drives->findData(prior))
                                                            : drives->findData(requested));
            }
            show_capacity();
            if (!requested.isEmpty() && drives->currentIndex() < 0) {
                scope->clear();
                discard_unavailable();
            } else if (!requested.isEmpty() && requested != prior) {
                scope->clear();
                reset();
            } else if (current.result.ready() && drives->findData(prior) < 0) {
                reset();
                status->setText(tr("The measured drive is unavailable. Reconnect it and measure again."));
            } else if (current.result.ready() && !result.same_folder)
                discard_unavailable();
            else if (!current.result.ready())
                reset();
            else if (const auto warning = history_warning(); !warning.isEmpty())
                service.notify(warning);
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

    static QTreeWidgetItem *row(const QString &name, qint64 allocated, qint64 files, qint64 total) {
        auto *item = new QTreeWidgetItem(QStringList{name, files ? QLocale{}.toString(files) : QStringLiteral("—"),
                                                     bytes(allocated), percent(allocated, total)});
        for (int column = 1; column < 4; ++column)
            item->setTextAlignment(column, Qt::AlignRight | Qt::AlignVCenter);
        if (total)
            item->setData(3, Qt::UserRole, double(allocated) / double(total));
        item->setToolTip(0, name.toHtmlEscaped());
        item->setToolTip(2, QLocale{}.toString(allocated));
        return item;
    }

    // Keep the full sorted survey accessible without creating a widget item for every directory at once.
    void add_children(QTreeWidgetItem *parent, int first, qint64 remaining, qint64 files) {
        const auto &all = current.result.folders;
        const auto &folder = all.at(parent->data(0, Qt::UserRole).toLongLong());
        const auto children = current.children.value(folder.name).indices;
        const auto icon = appearance::icon("folder", folders->palette().color(QPalette::Link));
        const auto end = qMin<qsizetype>(first + 100, children.size());
        for (int i = first; i < end; ++i) {
            const auto index = children.at(i);
            const auto &child = all.at(index);
            remaining -= child.allocated;
            files -= child.files;
            auto *item = row(QFileInfo(child.name).fileName(), child.allocated, child.files, folder.allocated);
            item->setIcon(0, icon);
            item->setToolTip(0, QDir::toNativeSeparators(child.name).toHtmlEscaped());
            item->setData(0, Qt::UserRole, index);
            if (current.children.contains(child.name) || child.files || child.allocated)
                item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
            parent->insertChild(i, item);
        }
        if (end < children.size()) {
            auto *more =
                row(tr("Show more folders · %1").arg(children.size() - end), remaining, files, folder.allocated);
            more->setIcon(0, appearance::icon("chevron_down", folders->palette().color(QPalette::Link)));
            more->setData(1, Qt::UserRole, files);
            more->setData(2, Qt::UserRole, remaining);
            parent->insertChild(int(end), more);
        }
    }

    void populate(QTreeWidgetItem *parent) {
        if (parent->childCount() || !parent->data(0, Qt::UserRole).isValid())
            return;
        const auto &all = current.result.folders;
        const auto &folder = all.at(parent->data(0, Qt::UserRole).toLongLong());
        const auto level = current.children.value(folder.name);
        const auto allocated = level.allocated;
        const auto files = level.files;
        add_children(parent, 0, allocated, files);
        if (allocated != folder.allocated || files != folder.files || !parent->childCount())
            parent->addChild(row(tr("Files here and directory data"), folder.allocated - allocated,
                                 folder.files - files, folder.allocated));
    }

    void explore(QTreeWidgetItem *item, QTreeWidgetItem *select = nullptr) {
        if (item->data(2, Qt::UserRole).isValid()) {
            auto *parent = item->parent();
            const int first = parent->indexOfChild(item);
            std::unique_ptr<QTreeWidgetItem> more(parent->takeChild(first));
            add_children(parent, first, more->data(2, Qt::UserRole).toLongLong(),
                         more->data(1, Qt::UserRole).toLongLong());
            folders->setCurrentItem(parent->child(first));
            return;
        }
        const auto index = item->data(0, Qt::UserRole);
        if (!index.isValid())
            return;
        populate(item);
        const bool at_root = !item->parent();
        folders->setRootIndex(at_root ? QModelIndex{} : folders->indexFromItem(item));
        up->setVisible(!at_root);
        const auto &folder = current.result.folders.at(index.toLongLong());
        location->setText(at_root ? tr("Double-click a folder or press Enter to explore it.")
                                  : QDir::toNativeSeparators(folder.name) + " · " + bytes(folder.allocated));
        item->setExpanded(true);
        folders->setCurrentItem(select ? select : item->child(0));
        folders->setFocus();
    }

    void show_changes() {
        const auto &result = current.result;
        const auto &change = current.change;
        growth->clear();
        growth->setVisible(!change.growth.isEmpty());
        if (!change.previous.isValid()) {
            if (!change.error.isEmpty()) {
                changes->setText(change.error);
                caveat->clear();
                return;
            }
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
            chart->hide();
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
        up->hide();
        location->setText(tr("Double-click a folder or press Enter to explore it."));
        if (const auto index = current.root_index; index >= 0) {
            const auto &root = result.folders.at(index);
            auto *item = row(QDir::toNativeSeparators(root.name), root.allocated, root.files, result.allocated);
            item->setData(0, Qt::UserRole, index);
            folders->addTopLevelItem(item);
            populate(item);
            item->setExpanded(true);
        }
        types->clear();
        for (const auto &type : result.categories)
            types->addTopLevelItem(row(group(type.name), type.allocated, type.files, result.allocated));
        show_changes();
        QStringList skipped;
        for (const auto &path : result.skipped)
            skipped.append(QDir::toNativeSeparators(path));
        skips->setPlainText(skipped.join('\n'));
        tabs->setTabVisible(3, result.skipped_count > 0);
        column->setStretch(column->count() - 1, 0);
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
                else if (current.change.incompatible_history.valid() || current.change.history_unavailable) {
                    last = {};
                    last.incompatible_history = current.change.incompatible_history;
                    last.history_unavailable = current.change.history_unavailable;
                }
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
                const auto &folder = result.result.folders.at(index);
                if (folder.name == root.path) {
                    result.root_index = index;
                    continue;
                }
                auto &level = result.children[QFileInfo(folder.name).path()];
                level.indices.append(index);
                level.allocated += folder.allocated;
                level.files += folder.files;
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
        if (busy || pending || !available())
            return;
        const auto expected = last.incompatible_history;
        const bool recover = expected.valid();
        const bool confirmed =
            recover
                ? confirm(this, tr("Recover measurement history?"),
                          tr("This history is incomplete or belongs to a different profile. Keep the old file "
                             "separately and start a new history the next time you save a measurement?"),
                          tr("Recover history"))
                : confirm(this, tr("Clear measurement history?"),
                          tr("Remove all saved storage measurements in this profile? Original files stay in place."),
                          tr("Clear history"));
        if (!confirmed || busy || pending || !available() || last.incompatible_history != expected)
            return;
        pending = true;
        actions();
        auto *watcher = new QFutureWatcher<bool>(this);
        connect(watcher, &QFutureWatcher<bool>::finished, this, [this, watcher, recover] {
            watcher->deleteLater();
            pending = false;
            if (watcher->result()) {
                last = {};
                current.change = {};
                if (current.result.ready())
                    show_result();
                else
                    reset();
                service.notify(recover ? tr("Previous history kept separately.") : tr("Measurement history cleared."));
            } else
                service.notify(recover ? tr("Could not recover measurement history.")
                                       : tr("Could not clear measurement history."));
            actions();
        });
        watcher->setFuture(QtConcurrent::run([path = service.settings.fileName(), expected] {
            return expected.valid() ? recover_history(path, expected) : clear_history(path);
        }));
    }

protected:
    void showEvent(QShowEvent *event) override {
        QWidget::showEvent(event);
        load_drives();
    }

    void resizeEvent(QResizeEvent *event) override {
        QWidget::resizeEvent(event);
        arrange_header();
    }

    void arrange_header() {
        header->setDirection(width() >= appearance::scaled(service.settings, 900) ? QBoxLayout::LeftToRight
                                                                                  : QBoxLayout::TopToBottom);
    }

public:
    void select_drive(const QString &device) {
        if (busy || (pending && !loading_drives) || !available())
            return;
        // Showing the page starts the inventory before the overview click handler resumes.
        // Match a device, never an old row number or a drive letter which could have been reused.
        requested_device = device;
        if (!loading_drives)
            load_drives();
    }

    explicit StorageView(DesktopService &owner) : service(owner) {
        setObjectName("storage_view");
        column->setContentsMargins(0, 0, 0, 0);
        column->setSpacing(10);
        column->addLayout(header);
        header->setSpacing(16);
        chart->setObjectName("storage_usage");
        chart->hide();
        header->addWidget(chart);
        auto *controls = new QVBoxLayout;
        controls->setSpacing(8);
        header->addLayout(controls, 1);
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
        controls->addLayout(drive_row);
        capacity->setObjectName("storage_capacity");
        capacity->hide();
        controls->addWidget(capacity);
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
        controls->addLayout(path_row);
        controls->addWidget(label(tr("Counts space on disk, including hidden files and items excluded from search. "
                                     "File contents stay unread. Links and inaccessible paths can leave gaps."),
                                  "caption"));
        auto *consent = new AdaptiveToolbar;
        save->setObjectName("storage_history_opt_in");
        clear->setObjectName("clear_storage_history");
        consent->addWidget(save, 1);
        consent->addWidget(clear);
        column->addLayout(consent);
        auto *retention =
            label(tr("Saved measurements keep paths, sizes, timestamps and IDs for files and folders locally. "
                     "The 32 most recent measurements are retained."),
                  "caption");
        retention->hide();
        save->setAccessibleDescription(retention->text());
        connect(save, &QCheckBox::toggled, retention, &QWidget::setVisible);
        column->addWidget(retention);
        status->setObjectName("storage_status");
        status->setTextInteractionFlags(Qt::TextSelectableByMouse);
        breakdown->setObjectName("storage_breakdown");
        status->setMinimumWidth(1);
        auto *summary_row = new QHBoxLayout;
        summary_row->addWidget(status, 1);
        cleanup->setObjectName("storage_cleanup");
        summary_row->addWidget(cleanup);
        column->addLayout(summary_row);
        column->addWidget(breakdown);
        tabs->setObjectName("storage_results");
        // A selected tab uses a heavier font. Give the bar the pane width so a change
        // in text metrics doesn't trigger scrollers while ample room remains.
        tabs->setDocumentMode(true);
        tabs->tabBar()->setExpanding(false);
        tabs->tabBar()->setObjectName("storage_tabs");
        folders->setObjectName("storage_folders");
        types->setObjectName("storage_types");
        growth->setObjectName("storage_growth");
        folders->setHeaderLabels({tr("Folder"), tr("Files"), tr("Space on disk"), tr("Share")});
        types->setHeaderLabels({tr("File type"), tr("Files"), tr("Space on disk"), tr("Share")});
        growth->setHeaderLabels({tr("Largest increases by folder"), tr("Growth")});
        for (auto *tree : {folders, types, growth}) {
            tree->setAccessibleName(tree->headerItem()->text(0));
            tree->setProperty("workspace_table", true);
            tree->setUniformRowHeights(true);
            tree->header()->setStretchLastSection(false);
            tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
            for (int column = 1; column < tree->columnCount(); ++column) {
                tree->headerItem()->setTextAlignment(column, Qt::AlignRight | Qt::AlignVCenter);
                tree->header()->setSectionResizeMode(column,
                                                     column == 3 ? QHeaderView::Fixed : QHeaderView::ResizeToContents);
            }
            tree->setRootIsDecorated(tree == folders);
            tree->setTextElideMode(Qt::ElideMiddle);
        }
        for (auto *tree : {folders, types})
            tree->setItemDelegateForColumn(3, new ShareDelegate(tree));
        folders->setExpandsOnDoubleClick(false);
        auto *browser = new QWidget;
        auto *body = new QVBoxLayout(browser);
        body->setContentsMargins(0, 8, 0, 0);
        auto *path = new QHBoxLayout;
        up->setObjectName("storage_up");
        location->setObjectName("storage_location");
        location->setTextInteractionFlags(Qt::TextSelectableByMouse);
        location->setMinimumWidth(1);
        path->addWidget(up);
        path->addWidget(location, 1);
        body->addLayout(path);
        body->addWidget(folders, 1);
        tabs->addTab(browser, tr("Folders"));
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
            arrange_header();
            chart->setMaximumWidth(appearance::scaled(service.settings, 368));
            for (auto *tree : {folders, types})
                tree->setColumnWidth(3, appearance::scaled(service.settings, 174));
            tabs->setMinimumHeight(appearance::scaled(service.settings, 255));
            growth->setMinimumHeight(appearance::scaled(service.settings, 124));
        };
        connect(&service, &DesktopService::appearance_changed, this, scale);
        scale();
        column->addWidget(tabs, 1);
        // Keep the form compact until the results take over the free space.
        column->addStretch(1);
        connect(drives, &QComboBox::activated, this, [this] {
            scope->clear();
            reset();
            show_capacity();
        });
        connect(refresh, &QPushButton::clicked, this, &StorageView::load_drives);
        connect(chart, &QAbstractButton::clicked, whole, &QPushButton::click);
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
        connect(folders, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem *item) { explore(item); });
        connect(up, &QPushButton::clicked, this, [this] {
            if (auto *current_folder = folders->itemFromIndex(folders->rootIndex()))
                explore(current_folder->parent(), current_folder);
        });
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

QAbstractButton *storage_volume_card(DesktopService &service, const storage_survey::volume &drive, QWidget *parent) {
    auto *card = new DriveCard(service, parent);
    card->setObjectName("storage_volume_card");
    card->display(drive, QCoreApplication::translate("StorageView", "Open in Drives"));
    QObject::connect(card, &QAbstractButton::clicked, &service, [&service, card, device = drive.device] {
        auto *window = card->window();
        service.navigate_from_ui("storage", window);
        if (auto *view = dynamic_cast<StorageView *>(window->findChild<QWidget *>("storage_view")))
            view->select_drive(device);
    });
    return card;
}

QWidget *storage_view(DesktopService &service, QWidget *parent) {
    auto *page = new StorageView(service);
    auto *area = ui_helpers::scroll(page);
    area->setParent(parent);
    return area;
}
