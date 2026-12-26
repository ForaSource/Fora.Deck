#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <limits>
#include <QApplication>
#include <QClipboard>
#include <QDialogButtonBox>
#include <QDrag>
#include <QFileDialog>
#include <QHeaderView>
#include <QImage>
#include <QScopeGuard>
#include <QShortcut>
#include <QTemporaryDir>
#include <QTreeWidget>
#include <QUuid>

#include "ArchiveStorage.h"
#include "attachment_export_dialog.h"
#include "attachments.h"
#include "DesktopService.h"
#include "NotificationBanner.h"
#include "PathHelpers.h"
#include "UiHelpers.h"

namespace {
using namespace ui_helpers;
using attachment_export::max_files;

// A recipient can ask Qt for the URLs after the set has changed or its dialog
// has closed. Keep exactly the approved selection, independent of the UI.
class AttachmentMimeData final : public QMimeData {
    const QVector<attachment_export::selection> files;

protected:
    QVariant retrieveData(const QString &type, QMetaType preferred) const override {
        if (!std::ranges::all_of(files, attachment_export::current))
            return {};
        return QMimeData::retrieveData(type, preferred);
    }

public:
    AttachmentMimeData(const QVector<attachment_export::selection> &files, const QMimeData &prepared) : files(files) {
        setUrls(prepared.urls());
        for (const auto &type : prepared.formats())
            if (type != "text/uri-list")
                setData(type, prepared.data(type));
    }
};

class AttachmentList final : public QTreeWidget {
    AttachmentSet &attachments;

protected:
    void startDrag(Qt::DropActions) override {
        if (auto *data = attachments.file_data()) {
            // Qt owns the drag. The X11 receiver can request the URLs after exec() returns.
            auto *drag = new QDrag(this);
            drag->setMimeData(data);
            drag->exec(Qt::CopyAction);
        }
    }

public:
    explicit AttachmentList(AttachmentSet &attachments) : attachments(attachments) {
        setObjectName("attachment_list");
        setAccessibleName(QCoreApplication::translate("Fora.Deck", "Attachments"));
        setHeaderLabels({QCoreApplication::translate("Fora.Deck", "File"),
                         QCoreApplication::translate("Fora.Deck", "Size"),
                         QCoreApplication::translate("Fora.Deck", "Folder")});
        setRootIsDecorated(false);
        setUniformRowHeights(true);
        setSelectionMode(QAbstractItemView::SingleSelection);
        setDragDropMode(QAbstractItemView::DragOnly);
        setDefaultDropAction(Qt::CopyAction);
        setEditTriggers(QAbstractItemView::NoEditTriggers);
        header()->setSectionResizeMode(0, QHeaderView::Stretch);
        header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        header()->setSectionResizeMode(2, QHeaderView::Stretch);
        setTextElideMode(Qt::ElideMiddle);
    }
};
}

class AttachmentSet::TemporaryImages {
    QString directory;
    QByteArray identity;
    QHash<QString, archive::revision> images;
#ifdef Q_OS_WIN
    HANDLE parent = INVALID_HANDLE_VALUE;
#else
    int parent = -1;
#endif

    void remove_image(const QString &name, const archive::revision &stamp) const {
        const auto path = QDir(directory).filePath(name);
#ifdef Q_OS_WIN
        // Disposition applies to this handle. A replacement must never be
        // removed by reopening the name after the last check.
        const auto handle =
            CreateFileW(QDir::toNativeSeparators(path).toStdWString().c_str(), DELETE | FILE_READ_ATTRIBUTES,
                        FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (handle == INVALID_HANDLE_VALUE)
            return;
        const auto close = qScopeGuard([&] { CloseHandle(handle); });
        if (available() && archive::storage::inspect_file(path) == stamp) {
            FILE_DISPOSITION_INFO disposition{TRUE};
            SetFileInformationByHandle(handle, FileDispositionInfo, &disposition, sizeof(disposition));
        }
#else
        QFile checked(path);
        if (!archive::storage::open_current(checked, stamp))
            return;
        struct stat opened {};
        struct stat entry {};
        const auto native = QFile::encodeName(name);
        if (available() && ::fstat(checked.handle(), &opened) == 0 &&
            ::fstatat(parent, native.constData(), &entry, AT_SYMLINK_NOFOLLOW) == 0 && opened.st_dev == entry.st_dev &&
            opened.st_ino == entry.st_ino && archive::storage::unchanged(checked, path, stamp))
            ::unlinkat(parent, native.constData(), 0);
#endif
    }

public:
    TemporaryImages() {
        const auto root = QDir::temp().canonicalPath();
        if (root.isEmpty() || root.startsWith("//"))
            return;
        QTemporaryDir owner(QDir(root).filePath("ForaDeck-attachments-XXXXXX"));
        // The user can put other files or their own export here. Never use
        // recursive cleanup, even if the original directory still exists.
        owner.setAutoRemove(false);
        if (!owner.isValid())
            return;
        directory = owner.path();
#ifdef Q_OS_WIN
        parent = CreateFileW(QDir::toNativeSeparators(directory).toStdWString().c_str(), FILE_READ_ATTRIBUTES,
                             FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                             FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
        if (parent == INVALID_HANDLE_VALUE)
            return;
#else
        const auto native = QFile::encodeName(directory);
        parent = ::open(native.constData(), O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
        struct stat opened {};
        struct stat entry {};
        if (parent < 0 || ::fstat(parent, &opened) != 0 || ::lstat(native.constData(), &entry) != 0 ||
            opened.st_dev != entry.st_dev || opened.st_ino != entry.st_ino)
            return;
#endif
        identity = archive::storage::inspect_space(directory, true).revision.identity;
    }

    Q_DISABLE_COPY_MOVE(TemporaryImages)

    ~TemporaryImages() {
        if (available()) {
            for (auto it = images.cbegin(); it != images.cend(); ++it)
                remove_image(it.key(), it.value());
        }
#ifdef Q_OS_WIN
        if (parent != INVALID_HANDLE_VALUE)
            CloseHandle(parent);
#else
        if (parent >= 0)
            ::close(parent);
#endif
        if (available())
            QDir().rmdir(directory);
    }

    const QString &path() const { return directory; }

    bool available() const {
        return !identity.isEmpty() && archive::storage::inspect_space(directory, true).revision.identity == identity;
    }

    item save(const QImage &image) {
        if (!available())
            return {};
        const auto name = QStringLiteral("clipboard-%1.png").arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
        const auto path = QDir(directory).filePath(name);
        QFile png(path);
#ifdef Q_OS_WIN
        if (!png.open(QIODevice::ReadWrite | QIODevice::NewOnly))
            return {};
#else
        const auto fd = ::openat(parent, QFile::encodeName(name).constData(),
                                 O_WRONLY | O_CLOEXEC | O_NOFOLLOW | O_CREAT | O_EXCL, 0600);
        if (fd < 0)
            return {};
        if (!png.open(fd, QIODevice::WriteOnly, QFileDevice::AutoCloseHandle)) {
            ::close(fd);
            return {};
        }
#endif
        // No pixels are written until the file and its parent are verified.
        const auto created = archive::storage::inspect_file(path);
        if (!created.valid() || !available() || !archive::storage::unchanged(png, path, created))
            return {};
        const bool saved = image.save(&png, "PNG") && png.flush();
        png.close();
        const auto stamp = archive::storage::inspect_file(path);
        if (!available() || !stamp.valid() || stamp.identity != created.identity)
            return {};
        images.insert(name, stamp);
        if (!saved || png.error() != QFileDevice::NoError)
            return {};
        return {path, stamp, FileManager::content_volume(path)};
    }
};

AttachmentSet::~AttachmentSet() = default;

AttachmentSet::AttachmentSet(DesktopService &service) : QObject(&service), service(service) {
    connect(this, &AttachmentSet::problem, this, [this](const QString &text) {
        if (!dialog || !dialog->isVisible())
            this->service.notify(text);
    });
    connect(&service, &DesktopService::profile_state_changed, this, [this] {
        if (this->service.restart_required()) {
            if (dialog)
                dialog->close();
            clear();
        }
    });
}

bool AttachmentSet::add(const QString &path) {
    if (service.restart_required())
        return false;
    const QFileInfo file(path);
    const auto canonical = file.canonicalFilePath();
    if (!file.isAbsolute() || canonical.isEmpty() || normalized_path(canonical) != normalized_path(path) ||
        !FileManager::accepts_file(path)) {
        emit problem(QCoreApplication::translate("Fora.Deck", "Choose an available local file."));
        return false;
    }
    const auto key = normalized_path(path);
    if (std::ranges::any_of(items, [&](const item &entry) { return normalized_path(entry.path) == key; })) {
        emit problem(QCoreApplication::translate("Fora.Deck", "This file is already in the set."));
        return false;
    }
    if (items.size() >= max_files) {
        emit problem(QCoreApplication::translate("Fora.Deck", "A set can hold up to %1 files.").arg(max_files));
        return false;
    }
    const auto stamp = archive::storage::inspect_file(canonical);
    const auto volume = FileManager::content_volume(canonical);
    if (!attachment_export::current({canonical, stamp, volume})) {
        emit problem(QCoreApplication::translate("Fora.Deck", "Choose an available local file."));
        return false;
    }
    items.append({canonical, stamp, volume});
    emit changed();
    return true;
}

bool AttachmentSet::paste_image(const QImage &image) {
    if (service.restart_required())
        return false;
    if (items.size() >= max_files) {
        emit problem(QCoreApplication::translate("Fora.Deck", "A set can hold up to %1 files.").arg(max_files));
        return false;
    }
    if (image.isNull() || image.sizeInBytes() > 160LL * 1024 * 1024 ||
        qint64(image.width()) * image.height() > 40000000) {
        emit problem(QCoreApplication::translate("Fora.Deck", "Paste an image up to 40 megapixels."));
        return false;
    }
    // Clipboard owners and drop targets may open the URL well after the dialog closes.
    // Keep private PNGs for this process, even after the set itself is cleared.
    if (!temporary || !temporary->available())
        temporary = std::make_unique<TemporaryImages>();
    auto file = temporary->save(image);
    if (!attachment_export::current(file) || !FileManager::accepts_file(file.path)) {
        emit problem(QCoreApplication::translate("Fora.Deck", "Could not create the temporary PNG."));
        return false;
    }
    items.append(std::move(file));
    emit changed();
    return true;
}

void AttachmentSet::remove(const qsizetype index) {
    if (index >= 0 && index < items.size()) {
        items.removeAt(index);
        emit changed();
    }
}

void AttachmentSet::clear() {
    if (items.isEmpty())
        return;
    items.clear();
    emit changed();
}

QStringList AttachmentSet::checked_paths() const {
    QStringList paths;
    for (const auto &entry : items) {
        const QFileInfo file(entry.path);
        if (!attachment_export::current(entry) || !FileManager::accepts_file(entry.path)) {
            emit problem(QCoreApplication::translate(
                             "Fora.Deck", "%1 changed or is unavailable. Remove it and review the set again.")
                             .arg(file.fileName()));
            return {};
        }
        paths.append(entry.path);
    }
    return paths;
}

QMimeData *AttachmentSet::file_data() const {
    const std::unique_ptr<QMimeData> prepared(ui_helpers::file_mime_data(checked_paths()));
    return prepared ? new AttachmentMimeData(items, *prepared) : nullptr;
}

void AttachmentSet::show(QWidget *parent) {
    using namespace ui_helpers;
    if (service.restart_required() || !parent)
        return;
    if (dialog) {
        dialog->show();
        dialog->raise();
        dialog->activateWindow();
        return;
    }
    auto *window = new QDialog(parent->window());
    dialog = window;
    window->setObjectName("attachments");
    window->setAttribute(Qt::WA_DeleteOnClose);
    window->setWindowTitle(QCoreApplication::translate("Fora.Deck", "Attachments"));
    ui_context context;
    context.settings = &service.settings;
    prepare_dialog(window, context, {720, 510}, {410, 340});
    auto *layout = settings_layout(window, QCoreApplication::translate("Fora.Deck", "Attachment set"));
    layout->addWidget(label(
        QCoreApplication::translate(
            "Fora.Deck",
            "Check the list, then drag any row to transfer all files. Clearing the set leaves the originals in place."),
        "muted"));
    auto *list = new AttachmentList(*this);
    layout->addWidget(list, 1);
    auto *summary = label({}, "caption");
    layout->addWidget(summary);
    auto *temporary_note = label(
        QCoreApplication::translate("Fora.Deck", "Clipboard PNGs stay available until you quit Fora.Deck."), "caption");
    layout->addWidget(temporary_note);
    auto *notice = new NotificationBanner(service.settings);
    layout->addWidget(notice);
    connect(this, &AttachmentSet::problem, notice, [notice](const QString &message) { notice->show_message(message); });
    connect(&service, &DesktopService::appearance_changed, notice, &NotificationBanner::refresh_appearance);
    auto *paste = button(QCoreApplication::translate("Fora.Deck", "Paste image as PNG"));
    paste->setObjectName("paste_png");
    auto *pick = button(QCoreApplication::translate("Fora.Deck", "Add files…"));
    auto *discard = button(QCoreApplication::translate("Fora.Deck", "Remove selected"));
    auto *empty = button(QCoreApplication::translate("Fora.Deck", "Clear set"));
    settings_actions(layout, {pick, paste, discard, empty});
    auto *copy = button(QCoreApplication::translate("Fora.Deck", "Copy files"), "primary");
    copy->setObjectName("copy_attachment_set");
    auto *close = button(QCoreApplication::translate("Fora.Deck", "Close"), "quiet");
    auto *share = button(QCoreApplication::translate("Fora.Deck", "Create a copy…"), nullptr, "folder");
    share->setObjectName("export_attachment_set");
    connect(share, &QPushButton::clicked, window, [this, window] { export_attachments(service, window, items); });
    settings_actions(layout, {copy, share, close});
    const auto refresh = [=, this] {
        const auto row = list->indexOfTopLevelItem(list->currentItem());
        list->clear();
        qint64 bytes = 0;
        bool has_png = false;
        for (const auto &entry : std::as_const(items)) {
            const QFileInfo file(entry.path);
            const auto directory = file.absolutePath();
            has_png |= temporary && normalized_path(directory) == normalized_path(temporary->path());
            auto *item = new QTreeWidgetItem(list, {file.fileName(), QLocale().formattedDataSize(entry.stamp.size),
                                                    QDir::toNativeSeparators(directory)});
            for (int column : {0, 2})
                item->setToolTip(column, QDir::toNativeSeparators(entry.path).toHtmlEscaped());
            if (qAddOverflow(bytes, entry.stamp.size, &bytes))
                bytes = std::numeric_limits<qint64>::max();
        }
        if (!items.isEmpty())
            list->setCurrentItem(list->topLevelItem(qBound(0, row, list->topLevelItemCount() - 1)));
        summary->setText(QCoreApplication::translate("Fora.Deck", "%1 files · %2")
                             .arg(items.size())
                             .arg(QLocale().formattedDataSize(bytes)));
        temporary_note->setVisible(has_png);
        copy->setEnabled(!items.isEmpty());
        share->setEnabled(!items.isEmpty());
        empty->setEnabled(!items.isEmpty());
        discard->setEnabled(list->currentItem());
    };
    connect(this, &AttachmentSet::changed, window, refresh);
    connect(list, &QTreeWidget::currentItemChanged, discard, [=](QTreeWidgetItem *item) { discard->setEnabled(item); });
    connect(pick, &QPushButton::clicked, window, [=, this] {
        const auto paths = QFileDialog::getOpenFileNames(window, pick->text());
        for (const auto &path : paths)
            add(path);
    });
    connect(discard, &QPushButton::clicked, window,
            [=, this] { remove(list->indexOfTopLevelItem(list->currentItem())); });
    connect(empty, &QPushButton::clicked, this, &AttachmentSet::clear);
    connect(paste, &QPushButton::clicked, window, [this] { paste_image(QApplication::clipboard()->image()); });
    connect(copy, &QPushButton::clicked, window, [this, notice] {
        if (auto *data = file_data()) {
            QApplication::clipboard()->setMimeData(data);
            notice->show_message(QCoreApplication::translate("Fora.Deck", "Files copied."));
        }
    });
    connect(new QShortcut(QKeySequence::Paste, window), &QShortcut::activated, paste, &QPushButton::click);
    connect(new QShortcut(QKeySequence::Copy, window), &QShortcut::activated, copy, &QPushButton::click);
    connect(close, &QPushButton::clicked, window, &QDialog::accept);
    // Accessibility clients can query a newly selected row's screen coordinates immediately.
    // The top-level window must already have a native surface when the first row is selected.
    window->open();
    refresh();
}
