#include <algorithm>
#include <limits>
#include <QApplication>
#include <QClipboard>
#include <QDialogButtonBox>
#include <QDrag>
#include <QFileDialog>
#include <QHeaderView>
#include <QImage>
#include <QSaveFile>
#include <QShortcut>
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
    if (!temporary)
        temporary = std::make_unique<QTemporaryDir>(QDir::temp().filePath("ForaDeck-attachments-XXXXXX"));
    const auto name = QStringLiteral("clipboard-%1.png").arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
    const auto path = temporary->isValid() ? temporary->filePath(name) : QString{};
    QSaveFile png(path);
    if (path.isEmpty() || !png.open(QIODevice::WriteOnly) || !image.save(&png, "PNG") || !png.commit()) {
        emit problem(QCoreApplication::translate("Fora.Deck", "Could not create the temporary PNG."));
        return false;
    }
    return add(path);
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
    return ui_helpers::file_mime_data(checked_paths());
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
