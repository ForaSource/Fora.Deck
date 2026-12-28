#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDrag>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QLineEdit>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPromise>
#include <QScrollArea>
#include <QScrollBar>
#include <QShortcut>
#include <QtConcurrent/QtConcurrentRun>
#include <QThreadPool>
#include <tuple>
#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

#include "attachments.h"
#include "ContentSpeech.h"
#include "ContentVideo.h"
#include "ContentWorker.h"
#include "DesktopService.h"
#include "NotificationBanner.h"
#include "PlatformIntegration.h"
#include "search_preview.h"
#include "UiHelpers.h"

namespace {
quint32 clipboard_sequence() {
#ifdef Q_OS_WIN
    // WM_CLIPBOARDUPDATE for a previous copy can arrive after a new decode starts.
    // The native sequence also detects a newer action before Qt delivers its notification.
    if (QGuiApplication::platformName() == "windows" || QGuiApplication::platformName() == "direct2d")
        return GetClipboardSequenceNumber();
#endif
    return 0;
}

bool same_version(const search_entry &entry) {
    const QFileInfo file(entry.path);
    return file.isFile() && file.size() == entry.size && file.lastModified().toMSecsSinceEpoch() == entry.modified &&
           (!entry.revision || FileManager::file_revision(entry.path) == entry.revision) &&
           (entry.type != search_entry::kind::working_file ||
            normalized_path(file.canonicalFilePath()) == normalized_path(entry.path));
}

QString unavailable() {
    return QCoreApplication::translate("Fora.Deck", "This file changed or is unavailable. Search again to check it.");
}

bool image_file(const search_entry &entry) {
    return ContentWorker::supports_image(entry.extension);
}

bool pdf_file(const search_entry &entry) {
    return entry.extension == "pdf" && entry.text_position > 0 && !entry.excerpt.isEmpty();
}

class PreviewTitle final : public QLabel {
    const QString title;
    void resizeEvent(QResizeEvent *event) override {
        QLabel::resizeEvent(event);
        setText(fontMetrics().elidedText(title, Qt::ElideMiddle, contentsRect().width()));
    }

public:
    explicit PreviewTitle(const QString &title) : QLabel(title), title(title) {
        setTextFormat(Qt::PlainText);
        setProperty("subheading", true);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        setToolTip(title);
        setAccessibleName(title);
    }
};

class PreviewActions final : public QScrollArea {
    void follow_focus() {
        auto *current = QApplication::focusWidget();
        if (current && widget() && widget()->isAncestorOf(current))
            ensureWidgetVisible(current, 0, 0);
    }
    void resizeEvent(QResizeEvent *event) override {
        QScrollArea::resizeEvent(event);
        // The toolbar may wrap after the viewport loses the scrollbar width.
        QTimer::singleShot(0, this, &PreviewActions::follow_focus);
    }
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (watched == window() && event->type() == QEvent::Resize)
            updateGeometry();
        return QScrollArea::eventFilter(watched, event);
    }

public:
    explicit PreviewActions(QWidget *actions, QWidget *owner) : QScrollArea(owner) {
        owner->installEventFilter(this);
        setWidgetResizable(true);
        setFrameShape(QFrame::NoFrame);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setWidget(actions);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        connect(qApp, &QApplication::focusChanged, this, &PreviewActions::follow_focus);
    }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override {
        const int spacing = widget()->layout()->spacing();
        const int row = qMax(1, minimumSizeHint().height() + spacing);
        // Leave most of the dialog for the file and fit whole rows before enabling scrolling.
        const int rows = qMax(1, (window()->height() * 2 / 5 + spacing) / row);
        return qMin(widget()->heightForWidth(width), rows * row - spacing);
    }
    QSize minimumSizeHint() const override { return {0, widget()->minimumSizeHint().height()}; }
    QSize sizeHint() const override { return widget()->sizeHint(); }
};

struct preview_data {
    content_documents::pdf_page page;
    QVector<content_documents::pdf_match> matches;
};
}

QString search_preview::media_time(qint64 milliseconds) {
    const auto seconds = milliseconds / 1000;
    return QStringLiteral("%1:%2:%3")
        .arg(seconds / 3600, 2, 10, QChar('0'))
        .arg((seconds / 60) % 60, 2, 10, QChar('0'))
        .arg(seconds % 60, 2, 10, QChar('0'));
}

QString search_preview::play_label(qint64 milliseconds) {
    const auto stamp = media_time(milliseconds);
    return QCoreApplication::translate("Fora.Deck", "Play from %1").arg(stamp.startsWith("00:") ? stamp.mid(3) : stamp);
}

void search_preview::play_at(DesktopService &service, const search_entry &entry, qint64 milliseconds) {
    if (milliseconds < 0 || !current(service, entry))
        return;
    auto *request = new QFutureWatcher<bool>(&service);
    QObject::connect(request, &QFutureWatcher<bool>::finished, &service, [request, &service, entry] {
        request->deleteLater();
        if (!request->result())
            service.notify(QCoreApplication::translate("Fora.Deck", "Could not open the file."));
        else if (current(service, entry, false))
            service.record_file_use(entry.path);
    });
    // Probing the local stream's start offset may take several seconds on a large file.
    request->setFuture(QtConcurrent::run([entry, milliseconds] {
        const auto start = entry.speech_ms == milliseconds ? qMax<qint64>(0, milliseconds - 1000) : milliseconds;
        return same_version(entry) && content_video::play_from(entry.path, start);
    }));
}

void search_preview::copy_time(DesktopService &service, const search_entry &entry, qint64 milliseconds) {
    if (milliseconds >= 0 && current(service, entry))
        QApplication::clipboard()->setText(media_time(milliseconds));
}

void search_preview::attach(DesktopService &service, const search_entry &entry) {
    if (current(service, entry) && service.attachments->add(entry.path))
        service.notify(
            QCoreApplication::translate("Fora.Deck", "Added to attachments · %1").arg(service.attachments->size()));
}

bool search_preview::confirm_saved_drive(DesktopService &service, const QString &path, QWidget *parent) {
    const auto key = FileManager::saved_path_identity(path);
    if (!service.files->saved_path_keys().contains(key) || service.files->saved_volume_bindings().contains(key))
        return true;
    bool cancelled = false;
    const QPointer<DesktopService> owner(&service);
    const QPointer<QWidget> source(parent);
    const bool allowed = service.files->confirm_saved_volume(path, [&](bool identifiable) {
        const auto text =
            identifiable
                ? QCoreApplication::translate(
                      "Fora.Deck", "The original drive for this saved file is unknown. Use the file on the current "
                                   "drive and remember this drive while it can be identified?\n\n%1")
                : QCoreApplication::translate("Fora.Deck",
                                              "This drive cannot be identified. Use this file just once?\n\n%1");
        QMessageBox prompt(QMessageBox::Question, QCoreApplication::translate("Fora.Deck", "Confirm saved file"),
                           text.arg(QDir::toNativeSeparators(path)), QMessageBox::Yes | QMessageBox::Cancel, parent);
        prompt.setObjectName("confirm_saved_drive");
        prompt.setProperty("foradeckPluginProtected", true);
        prompt.setTextFormat(Qt::PlainText);
        prompt.setDefaultButton(QMessageBox::Cancel);
        prompt.setEscapeButton(QMessageBox::Cancel);
        prompt.button(QMessageBox::Yes)->setText(QCoreApplication::translate("Fora.Deck", "Use this file"));
        cancelled = prompt.exec() != QMessageBox::Yes;
        return !cancelled && source && owner && !service.profile_busy() && !service.restart_required();
    });
    if (!allowed && owner && !cancelled)
        service.notify(unavailable());
    return allowed && source && owner;
}

bool search_preview::current(DesktopService &service, const search_entry &entry, bool report) {
    if (entry.is_file() && entry.available && !entry.path.isEmpty() && !service.profile_busy() &&
        !service.restart_required() && same_version(entry) &&
        service.files->can_open_match(entry.path, entry.volume_root, entry.volume_device, !entry.match_detail.isEmpty(),
                                      entry.size, entry.modified, entry.revision))
        return true;
    if (report)
        service.notify(unavailable());
    return false;
}

QMimeData *search_preview::file_data(DesktopService &service, const search_entry &entry) {
    if (!current(service, entry))
        return nullptr;
    const auto revoked = std::make_shared<bool>(false);
    auto *data = ui_helpers::file_mime_data({entry.path}, [owner = QPointer(&service), entry, revoked] {
        return !*revoked && owner && current(*owner, entry, false);
    });
    if (data && entry.type == search_entry::kind::working_file && !entry.saved) {
        // A filename hit can outlive its search scope on the clipboard. Restoring
        // the folder must not reactivate an offer made before it was disconnected.
        auto *files = service.files;
        const auto scope = files->analysis_scope().key;
        QObject::connect(files, &FileManager::configuration_changed, data, [files, scope, revoked] {
            if (files->analysis_scope().key != scope)
                *revoked = true;
        });
    }
    return data;
}

void search_preview::copy_file(DesktopService &service, const search_entry &entry) {
    if (auto *data = file_data(service, entry)) {
        QApplication::clipboard()->setMimeData(data);
        service.notify(
            QCoreApplication::translate("Fora.Deck", "File copied. Paste it into a compatible application."));
    }
}

void search_preview::copy_image(DesktopService &service, const search_entry &entry, bool from_menu) {
    copy_image(service, entry, from_menu, [](const QString &path, const content_index::cancellation &cancelled) {
        return ContentWorker::read_image(path, 0, cancelled);
    });
}

void search_preview::copy_image(DesktopService &service, const search_entry &entry, bool from_menu,
                                image_decoder decode) {
    if (!image_file(entry) || !current(service, entry))
        return;
    // Both windows share one clipboard. Keep one full-size decode and at most one waiting request.
    static auto *pool = [] {
        auto *queue = new QThreadPool(qApp);
        queue->setMaxThreadCount(1);
        return queue;
    }();
    static QPointer<QFutureWatcher<QImage>> pending;
    const auto cancel_pending = [] {
        if (!pending)
            return;
        auto *previous = pending.data();
        pending.clear();
        previous->cancel();
        previous->deleteLater();
        pool->clear();
    };
    cancel_pending();
    auto *read = new QFutureWatcher<QImage>(&service);
    pending = read;
    const auto superseded = [read, cancel_pending] {
        if (pending == read)
            cancel_pending();
    };
    auto *clipboard = QApplication::clipboard();
    const auto sequence = clipboard_sequence();
    if (QGuiApplication::platformName().startsWith("wayland")) {
        // Closing a Wayland menu reoffers the selection when keyboard focus
        // returns. Qt can announce the same local object more than once, or
        // create a fresh offer for an external owner. Never request its data.
        const QPointer<const QMimeData> owned(clipboard->ownsClipboard() ? clipboard->mimeData() : nullptr);
        const auto offered_formats = [clipboard] {
            const auto *offer = clipboard->mimeData();
            return offer ? offer->formats() : QStringList{};
        };
        const auto previous = from_menu && !owned ? offered_formats() : QStringList{};
        QObject::connect(qApp, &QGuiApplication::applicationStateChanged, read,
                         [superseded](Qt::ApplicationState state) {
                             if (state != Qt::ApplicationActive)
                                 superseded();
                         });
        QObject::connect(clipboard, &QClipboard::dataChanged, read, [=, returning = from_menu && !owned]() mutable {
            if (owned && clipboard->ownsClipboard() && clipboard->mimeData() == owned.data())
                return;
            if (returning && !clipboard->ownsClipboard() && offered_formats() == previous) {
                returning = false;
                return;
            }
            superseded();
        });
    } else if (!sequence) {
        QObject::connect(clipboard, &QClipboard::dataChanged, read, superseded);
    }
    QObject::connect(service.files, &FileManager::configuration_changed, read, superseded);
    QObject::connect(&service, &QObject::destroyed, read, superseded);
    QObject::connect(&service, &DesktopService::profile_state_changed, read, [&service, superseded] {
        if (service.profile_busy() || service.restart_required())
            superseded();
    });
    QObject::connect(read, &QFutureWatcher<QImage>::finished, &service, [=, &service] {
        read->deleteLater();
        if (pending != read)
            return;
        pending.clear();
        if ((sequence && clipboard_sequence() != sequence) || !current(service, entry))
            return;
        const auto pixels = read->result();
        if (pixels.isNull()) {
            service.notify(QCoreApplication::translate("Fora.Deck", "Could not read the image. Try copying the file."));
            return;
        }
        clipboard->setImage(pixels);
        service.notify(QCoreApplication::translate("Fora.Deck", "Image copied."));
    });
    read->setFuture(QtConcurrent::run(pool, [entry, scope = service.files->analysis_scope(), sequence,
                                             decode = std::move(decode)](QPromise<QImage> &promise) {
        const auto cancelled = [&] { return promise.isCanceled() || (sequence && clipboard_sequence() != sequence); };
        const bool allowed = !cancelled() && same_version(entry) &&
                             FileManager::can_open(entry.path, entry.volume_root, entry.volume_device) &&
                             (entry.match_detail.isEmpty() || scope.allows(entry.path));
        promise.addResult(allowed && !cancelled() ? decode(entry.path, cancelled) : QImage{});
    }));
}

void search_preview::copy_excerpt(DesktopService &service, const search_entry &entry, const bool include_source,
                                  const QString &selection) {
    if (entry.excerpt.isEmpty() || !current(service, entry))
        return;
    auto text = selection.isEmpty() ? entry.excerpt : selection;
    if (include_source) {
        text += '\n' + QDir::toNativeSeparators(entry.path);
        if (!entry.location_label.isEmpty())
            text += " · " + entry.location_label;
    }
    QApplication::clipboard()->setText(text);
}

void search_preview::reveal(DesktopService &service, const search_entry &entry) {
    if (!current(service, entry))
        return;
    auto *request = new QFutureWatcher<bool>(&service);
    QObject::connect(request, &QFutureWatcher<bool>::finished, &service, [request, &service] {
        request->deleteLater();
        if (!request->result())
            service.notify(QCoreApplication::translate("Fora.Deck", "Could not open the folder."));
    });
    request->setFuture(QtConcurrent::run(desktop_platform::reveal_file, entry.path));
}

class PreviewImage final : public QWidget {
    QImage pixels;
    QRect focus;
    bool zoomed = false;
    QPoint origin;
    int maximum_height;

protected:
    void paintEvent(QPaintEvent *) override {
        if (pixels.isNull())
            return;
        QPainter painter(this);
        painter.setRenderHint(QPainter::SmoothPixmapTransform);
        auto source = pixels.rect();
        if (zoomed && focus.isValid() && width() > 0 && height() > 0) {
            const int w = qMin(pixels.width(), qMax(width(), focus.width() + 72));
            const int h = qMin(pixels.height(), qMax(w * height() / width(), focus.height() + 72));
            source.setSize({w, h});
            source.moveLeft(qBound(0, focus.center().x() - w / 2, pixels.width() - w));
            source.moveTop(qBound(0, focus.center().y() - h / 2, pixels.height() - h));
        }
        QRect target({}, source.size().scaled(size(), Qt::KeepAspectRatio));
        target.moveCenter(rect().center());
        painter.drawImage(target, pixels, source);
    }
    void mousePressEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton)
            origin = event->position().toPoint();
    }
    void mouseMoveEvent(QMouseEvent *event) override {
        if (!(event->buttons() & Qt::LeftButton) || pixels.isNull() ||
            (event->position().toPoint() - origin).manhattanLength() < QApplication::startDragDistance())
            return;
        if (auto *data = transfer()) {
            // Qt owns the drag. The X11 receiver can request the URLs after exec() returns.
            auto *drag = new QDrag(this);
            drag->setMimeData(data);
            drag->setPixmap(QPixmap::fromImage(pixels.scaled(96, 96, Qt::KeepAspectRatio, Qt::SmoothTransformation)));
            drag->exec(Qt::CopyAction, Qt::CopyAction);
        }
    }

public:
    std::function<QMimeData *()> transfer;
    PreviewImage(const int height, QWidget *parent) : QWidget(parent), maximum_height(height) {
        setObjectName("preview_image");
        setAccessibleName(QCoreApplication::translate("Fora.Deck", "File preview"));
        setToolTip(QCoreApplication::translate("Fora.Deck", "Drag the file into a chat or editor."));
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        setCursor(Qt::OpenHandCursor);
    }
    void set_zoomed(bool enabled) {
        zoomed = enabled;
        update();
    }
    void set_image(QImage value, const QRect &highlight = {}) {
        pixels = std::move(value);
        focus = highlight;
        setVisible(!pixels.isNull());
        updateGeometry();
        update();
    }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override {
        return pixels.isNull() ? 0 : pixels.size().scaled(width, maximum_height, Qt::KeepAspectRatio).height();
    }
    QSize sizeHint() const override { return {320, heightForWidth(320)}; }
};

SearchPreview::SearchPreview(DesktopService &service, const bool enlarged, QWidget *parent, QWidget *fixed_actions)
    : SearchPreview(service, enlarged, parent, fixed_actions, content_video::preview_frame, content_video::can_seek) {
}

SearchPreview::SearchPreview(DesktopService &service, const bool enlarged, QWidget *parent, QWidget *fixed_actions,
                             search_preview::frame_decoder read_frame, std::function<bool()> can_seek)
    : QWidget(parent), service(service), enlarged(enlarged), read_frame(std::move(read_frame)),
      can_seek(std::move(can_seek)) {
    using namespace ui_helpers;
    setObjectName("search_preview");
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(6);
    pdf_tools = new QWidget;
    auto *navigation = new QHBoxLayout(pdf_tools);
    navigation->setContentsMargins(0, 0, 0, 0);
    const auto control = [&](const char *name, const QString &caption, const QString &icon,
                             const QKeySequence &shortcut, const auto &handler) {
        auto *action = button({}, "quiet", icon);
        action->setObjectName(name);
        action->setAccessibleName(caption);
        action->setToolTip(caption + " · " + shortcut.toString(QKeySequence::NativeText));
        action->setFixedWidth(appearance::scaled(service.settings, 38));
        auto *key = new QShortcut(shortcut, pdf_tools);
        connect(key, &QShortcut::activated, action, &QPushButton::click);
        connect(action, &QPushButton::clicked, this, handler);
        return action;
    };
    previous = control("previous_match", QCoreApplication::translate("Fora.Deck", "Previous match"), "chevron_left",
                       QKeySequence(Qt::CTRL | Qt::Key_PageUp), [this] { choose_match(current_match - 1); });
    next = control("next_match", QCoreApplication::translate("Fora.Deck", "Next match"), "chevron_right",
                   QKeySequence(Qt::CTRL | Qt::Key_PageDown), [this] { choose_match(current_match + 1); });
    position = label({});
    position->setObjectName("pdf_position");
    position->setAlignment(Qt::AlignCenter);
    navigation->addWidget(previous);
    navigation->addWidget(position, 1);
    navigation->addWidget(next);
    layout->addWidget(pdf_tools);
    image = new PreviewImage(appearance::scaled(service.settings, enlarged ? 640 : 290), this);
    image->transfer = [this] { return search_preview::file_data(this->service, item); };
    layout->addWidget(image);
    status = label({}, "muted");
    status->setObjectName("preview_status");
    layout->addWidget(status);
    speech_hint = label(
        QCoreApplication::translate("Fora.Deck", "To find spoken words, enable speech recognition in Smart search."),
        "muted");
    speech_hint->setObjectName("speech_hint");
    layout->addWidget(speech_hint);
    quote = new QPlainTextEdit;
    quote->setObjectName("match_context");
    quote->setReadOnly(true);
    quote->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Match in context"));
    quote->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    quote->setMinimumWidth(0);
    layout->addWidget(quote);
    auto *actions = new AdaptiveToolbar;
    if (fixed_actions)
        fixed_actions->setLayout(actions);
    else
        layout->addLayout(actions);
    moments = new QComboBox;
    moments->setObjectName("match_moment");
    moments->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Matching moments"));
    actions->addWidget(moments);
    connect(moments, &QComboBox::currentIndexChanged, this, &SearchPreview::update_moment);
    const auto add = [this, actions](const char *name, const QString &caption, const auto &handler) {
        auto *action = button(caption, "quiet");
        action->setObjectName(name);
        actions->addWidget(action);
        connect(action, &QPushButton::clicked, this, handler);
        return action;
    };
    play = add("play_at", {},
               [this] { search_preview::play_at(this->service, item, moments->currentData().toLongLong()); });
    copy_moment = add("copy_time", QCoreApplication::translate("Fora.Deck", "Copy time"),
                      [this] { search_preview::copy_time(this->service, item, moments->currentData().toLongLong()); });
    add("copy_file", QCoreApplication::translate("Fora.Deck", "Copy file"),
        [this] { search_preview::copy_file(this->service, item); });
    copy_pixels = add("copy_image", QCoreApplication::translate("Fora.Deck", "Copy image"),
                      [this] { search_preview::copy_image(this->service, item); });
    copy_text =
        add("copy_excerpt", QCoreApplication::translate("Fora.Deck", "Copy excerpt"), [this] { copy_quote(false); });
    copy_source = add("copy_with_source", QCoreApplication::translate("Fora.Deck", "Copy with source"),
                      [this] { copy_quote(true); });
    add("add_attachment", QCoreApplication::translate("Fora.Deck", "Add to attachments"),
        [this] { search_preview::attach(this->service, item); });
    zoom = button(QCoreApplication::translate("Fora.Deck", "Zoom to match"), "quiet");
    zoom->setObjectName("zoom_match");
    navigation->addWidget(zoom);
    zoom->setCheckable(true);
    connect(zoom, &QPushButton::toggled, this, [this](bool active) {
        image->set_zoomed(active);
        zoom->setText(active ? QCoreApplication::translate("Fora.Deck", "Fit page")
                             : QCoreApplication::translate("Fora.Deck", "Zoom to match"));
    });
    expand = add("expand_preview", QCoreApplication::translate("SearchPreview", "Preview"),
                 [this] { search_preview::open(this->service, item, this); });
    if (enlarged) {
        add("copy_path", QCoreApplication::translate("Fora.Deck", "Copy path"),
            [this] { QApplication::clipboard()->setText(QDir::toNativeSeparators(item.path)); });
        add("show_in_folder", QCoreApplication::translate("Fora.Deck", "Show in folder"),
            [this] { search_preview::reveal(this->service, item); });
    }
    delay.setSingleShot(true);
    delay.setInterval(enlarged ? 0 : 90);
    connect(&delay, &QTimer::timeout, this, &SearchPreview::read);
    connect(service.files, &FileManager::configuration_changed, this, [this] { set_entry({}); });
    connect(&service, &DesktopService::profile_state_changed, this,
            [this] { setEnabled(!this->service.profile_busy() && !this->service.restart_required()); });
    hide();
}

SearchPreview::~SearchPreview() {
    clear_request();
}

void SearchPreview::clear_request() {
    delay.stop();
    if (cancelled)
        cancelled->store(true);
}

void SearchPreview::set_entry(const search_entry &entry) {
    const auto preview_fields = [](const search_entry &row) {
        return std::tie(row.type, row.path, row.available, row.volume_root, row.volume_device, row.size, row.modified,
                        row.revision, row.extension, row.match_detail, row.excerpt, row.moments, row.speech_ms,
                        row.text_position, row.location_label, row.context, row.highlights, row.phrase);
    };
    if (preview_fields(item) == preview_fields(entry)) {
        // Keep navigation and outstanding reads. Actions still need the latest saved-link state.
        item = entry;
        return;
    }
    clear_request();
    item = entry;
    matches.clear();
    current_match = 0;
    quote_location = entry.location_label;
    zoom->setChecked(!enlarged);
    image->set_zoomed(zoom->isChecked());
    update_pdf_tools(false);
    image->set_image({});
    quote->clear();
    const bool available = entry.is_file() && entry.available && !entry.path.isEmpty();
    setVisible(available);
    if (!available)
        return;
    const bool picture = image_file(entry);
    const bool text = !entry.excerpt.isEmpty();
    {
        const QSignalBlocker block(moments);
        moments->clear();
        if (entry.speech_ms >= 0)
            moments->addItem(QCoreApplication::translate("Fora.Deck", "Speech at %1")
                                 .arg(search_preview::media_time(entry.speech_ms)),
                             entry.speech_ms);
        for (const auto time : entry.moments)
            if (time != entry.speech_ms)
                moments->addItem(search_preview::media_time(time), time);
    }
    speech_hint->setVisible(!entry.moments.isEmpty() && entry.speech_ms < 0 &&
                            !content_speech::available(service.files->analysis_scope().features.speech_model));
    expand->setVisible(!enlarged && (picture || text || moments->count()));
    copy_pixels->setVisible(picture);
    copy_text->setVisible(text);
    copy_source->setVisible(text);
    quote->setVisible(text);
    copy_text->setEnabled(true);
    copy_source->setEnabled(true);
    if (text)
        update_quote(item.context.isEmpty() ? item.excerpt : item.context, item.highlights);
    update_moment();
}

void SearchPreview::update_moment() {
    const bool present = moments->currentIndex() >= 0;
    moments->setVisible(moments->count() > 1);
    copy_moment->setVisible(present);
    const bool playable = present && can_seek();
    play->setVisible(playable);
    if (playable)
        play->setText(search_preview::play_label(moments->currentData().toLongLong()));
    clear_request();
    image->set_image({});
    const bool load = image_file(item) || pdf_file(item) || (present && content_video::supported(item.extension));
    status->setVisible(load);
    status->setText(QCoreApplication::translate("Fora.Deck", "Loading preview…"));
    if (load)
        delay.start();
}

void SearchPreview::choose_match(int index) {
    if (index < 0 || index >= qMin(matches.size(), content_documents::pdf_match_limit) || index == current_match ||
        !search_preview::current(service, item))
        return;
    current_match = index;
    quote->clear();
    copy_text->setEnabled(false);
    copy_source->setEnabled(false);
    update_pdf_tools(false);
    update_moment();
}

void SearchPreview::update_pdf_tools(bool focus) {
    const bool document = pdf_file(item);
    pdf_tools->setVisible(document);
    zoom->setVisible(document && focus);
    if (!document)
        return;
    const auto count = qMin(matches.size(), content_documents::pdf_match_limit);
    previous->setVisible(count > 1);
    next->setVisible(count > 1);
    previous->setEnabled(current_match > 0);
    next->setEnabled(current_match + 1 < count);
    if (matches.isEmpty()) {
        position->setText(item.location_label);
        return;
    }
    quote_location = QCoreApplication::translate("Fora.Deck", "Page %1").arg(matches.at(current_match).page);
    position->setText(quote_location + " · " + QString::number(current_match + 1) + " / " + QString::number(count) +
                      (matches.size() > count ? "+" : ""));
}

void SearchPreview::copy_quote(bool include_source) {
    const auto cursor = quote->textCursor();
    const auto text =
        cursor.hasSelection() ? cursor.selectedText().replace(QChar::ParagraphSeparator, '\n') : quote->toPlainText();
    auto source = item;
    source.location_label = quote_location;
    search_preview::copy_excerpt(service, source, include_source, text);
}

void SearchPreview::update_quote(const QString &context, const QVector<QPair<int, int>> &highlights) {
    quote->setPlainText(context);
    QList<QTextEdit::ExtraSelection> marks;
    for (const auto &[start, length] : highlights) {
        if (start < 0 || length < 1 || start + length >= quote->document()->characterCount())
            continue;
        QTextEdit::ExtraSelection mark;
        mark.cursor = QTextCursor(quote->document());
        mark.cursor.setPosition(start);
        mark.cursor.setPosition(start + length, QTextCursor::KeepAnchor);
        mark.format.setFontWeight(QFont::Bold);
        mark.format.setFontUnderline(true);
        mark.format.setForeground(quote->palette().brush(QPalette::Link));
        marks.append(mark);
    }
    quote->setExtraSelections(marks);
    const int lines = enlarged ? 9 : 5;
    quote->setFixedHeight(quote->fontMetrics().lineSpacing() * lines + appearance::scaled(service.settings, 22));
    if (!marks.isEmpty()) {
        auto cursor = marks.first().cursor;
        cursor.clearSelection();
        quote->setTextCursor(cursor);
        QTimer::singleShot(0, quote, &QPlainTextEdit::centerCursor);
    }
}

void SearchPreview::read() {
    const auto entry = item;
    const auto moment = moments->currentIndex() >= 0 ? moments->currentData().toLongLong() : -1;
    cancelled = std::make_shared<std::atomic_bool>(false);
    auto *reader = new QFutureWatcher<preview_data>(this);
    connect(reader, &QFutureWatcher<preview_data>::finished, this, [this, reader, token = cancelled] {
        reader->deleteLater();
        if (token->load())
            return;
        const auto result = reader->result();
        image->set_image(result.page.image, result.page.focus);
        if (pdf_file(item)) {
            if (!result.matches.isEmpty())
                matches = result.matches;
            update_pdf_tools(result.page.focus.isValid());
            if (!result.page.context.isEmpty()) {
                update_quote(result.page.context, result.page.highlights);
                copy_text->setEnabled(true);
                copy_source->setEnabled(true);
            }
        }
        status->setText(QCoreApplication::translate("Fora.Deck", "Preview unavailable"));
        status->setVisible(result.page.image.isNull());
    });
    reader->setFuture(QtConcurrent::run([entry, moment, token = cancelled, scope = service.files->analysis_scope(),
                                         side = enlarged ? 2560 : 1024, positions = matches, index = current_match,
                                         read_frame = read_frame] {
        if (token->load() || !same_version(entry) ||
            !FileManager::can_open(entry.path, entry.volume_root, entry.volume_device) ||
            (!entry.match_detail.isEmpty() && !scope.allows(entry.path)))
            return preview_data{};
        const auto stop = [token] { return token->load(); };
        preview_data result;
        if (pdf_file(entry)) {
            result.matches = positions;
            if (result.matches.isEmpty()) {
                file_match match;
                match.path = entry.path;
                match.volume_root = entry.volume_root;
                match.volume_device = entry.volume_device;
                match.size = entry.size;
                match.modified = entry.modified;
                match.revision = entry.revision;
                match.extension = entry.extension;
                match.phrase = entry.phrase;
                result.matches = content_index::pdf_matches(scope, match, stop);
            }
            if (!result.matches.isEmpty())
                result.page = content_documents::render_page(entry.path, result.matches, index, side, stop);
        } else if (moment >= 0)
            result.page.image = read_frame(entry.path, moment, stop);
        else
            result.page.image = ContentWorker::read_image(entry.path, side, stop);
        return stop() || !same_version(entry) ? preview_data{} : result;
    }));
}

QDialog *search_preview::open(DesktopService &service, const search_entry &entry, QWidget *owner) {
    using namespace ui_helpers;
    if (!current(service, entry))
        return nullptr;
    auto *dialog = new QDialog(owner);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName("file_preview_dialog");
    dialog->setWindowTitle(QCoreApplication::translate("SearchPreview", "Preview") + " · " + entry.title);
    ui_context context;
    context.settings = &service.settings;
    prepare_dialog(dialog, context, QSize(820, 660));
    auto *layout = new QVBoxLayout(dialog);
    auto *contents = new QWidget;
    auto *body = new QVBoxLayout(contents);
    auto *name = new PreviewTitle(entry.title);
    body->addWidget(name);
    // An unbroken path must stay selectable without widening the image or quote beyond the viewport.
    auto *path = new QLineEdit(QDir::toNativeSeparators(entry.path));
    path->setObjectName("preview_path");
    path->setReadOnly(true);
    path->setFrame(false);
    path->setToolTip(path->text());
    path->setAccessibleName(path->text());
    path->setCursorPosition(0);
    body->addWidget(path);
    if (!entry.location_label.isEmpty() && !pdf_file(entry))
        body->addWidget(label(entry.location_label));
    // Keep transfer controls reachable even when a tall screenshot or a PDF needs scrolling.
    auto *actions = new QWidget(dialog);
    actions->setObjectName("preview_actions");
    auto *preview = new SearchPreview(service, true, contents, actions);
    preview->set_entry(entry);
    body->addWidget(preview);
    body->addStretch();
    auto *area = scroll(contents);
    area->setObjectName("preview_scroll");
    layout->addWidget(area, 1);
    auto *notice = new NotificationBanner(service.settings, 0, 7000);
    layout->addWidget(notice);
    QObject::connect(&service, &DesktopService::message, notice,
                     [notice](const QString &text) { notice->show_message(text); });
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    QObject::connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
    auto *footer = new QHBoxLayout;
    auto *commands = new PreviewActions(actions, dialog);
    commands->setObjectName("preview_commands");
    footer->addWidget(commands, 1);
    footer->addWidget(buttons, 0, Qt::AlignBottom);
    layout->addLayout(footer);
    QObject::connect(service.files, &FileManager::configuration_changed, dialog, &QDialog::reject);
    QObject::connect(service.files, &FileManager::index_refreshed, dialog, [&service, entry, dialog] {
        if (!current(service, entry))
            dialog->reject();
    });
    auto *toggle = new QAction(dialog);
    toggle->setShortcut(QKeySequence(Qt::Key_F3));
    dialog->addAction(toggle);
    QObject::connect(toggle, &QAction::triggered, dialog, &QDialog::reject);
    dialog->open();
    return dialog;
}
