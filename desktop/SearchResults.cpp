#include <algorithm>
#include <QApplication>
#include <QClipboard>
#include <QDialog>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QPainterPath>
#include <QScrollBar>
#include <QStyledItemDelegate>
#include <QtConcurrent/QtConcurrentRun>
#include <QTextLayout>
#include <QUrl>

#include "appearance.h"
#include "ContentModels.h"
#include "ContentVideo.h"
#include "ContentWorker.h"
#include "DesktopService.h"
#include "editors.h"
#include "FileQuery.h"
#include "LibraryViews.h"
#include "PathHelpers.h"
#include "PlatformIntegration.h"
#include "PluginApi.h"
#include "PluginPresentation.h"
#include "search_preview.h"
#include "SearchQuery.h"
#include "SearchResults.h"
#include "UiHelpers.h"

using search_preview::media_time;

class SearchResultModel : public QAbstractTableModel {
    bool compact;
    LibraryModel &library;
    DesktopService &service;

public:
    QVector<search_entry> entries;
    int hint_height = 0;
    std::function<void(const search_entry &, bool)> favorite_changed;
    explicit SearchResultModel(const bool compact, DesktopService &service, QObject *const parent)
        : QAbstractTableModel(parent), compact(compact), library(service.model), service(service) {
        connect(&library, &LibraryModel::icon_ready, this, [this] {
            // Repaint visible rows, including icon requests deferred by the shared queue limit.
            if (!entries.isEmpty())
                emit dataChanged(index(0, 0), index(rowCount() - 1, 0), {Qt::DecorationRole});
        });
    }
    int columnCount(const QModelIndex &parent = {}) const override { return parent.isValid() ? 0 : compact ? 1 : 5; }
    QVariant headerData(const int section, const Qt::Orientation orientation, const int role) const override {
        if (orientation != Qt::Horizontal || role != Qt::DisplayRole)
            return {};
        return section == 0   ? QCoreApplication::translate("Fora.Deck", "File")
               : section == 1 ? QCoreApplication::translate("Fora.Deck", "Tags")
               : section == 2 ? QCoreApplication::translate("Fora.Deck", "Extension")
               : section == 3 ? QCoreApplication::translate("Fora.Deck", "Date added")
                              : QCoreApplication::translate("Fora.Deck", "Folder");
    }
    int rowCount(const QModelIndex &parent = {}) const override {
        return parent.isValid() ? 0 : static_cast<int>(entries.size());
    }
    QIcon file_icon(const search_entry &entry, QSize *image_size = nullptr) const {
        if (entry.available && entry.is_file())
            return library.file_icon(entry.path, entry.modified, entry.size, entry.revision, image_size);
        return appearance::icon(entry.available && entry.type == search_entry::kind::directory ? "folder" : "file");
    }
    QVariant data(const QModelIndex &index, const int role) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= entries.size())
            return {};
        const auto &entry = entries[index.row()];
        if (role == Qt::SizeHintRole && entry.type == search_entry::kind::message)
            return QSize(0, hint_height);
        if (role == Qt::DisplayRole) {
            if (index.column() == 1)
                return entry.tags.join(", ");
            if (index.column() == 2)
                return entry.extension;
            if (index.column() == 3)
                return entry.added > 0
                           ? QLocale{}.toString(QDateTime::fromMSecsSinceEpoch(entry.added), QLocale::ShortFormat)
                           : QString::fromUtf8("—");
            if (index.column() == 4)
                return QDir::toNativeSeparators(QFileInfo(entry.path).absolutePath());
            if (!entry.match_detail.isEmpty() && !entry.reveal_only())
                return entry.match_detail + " · " + entry.title;
            return entry.available
                       ? entry.title
                       : entry.title + " · " + QCoreApplication::translate("Fora.Deck", "Source or file unavailable");
        }
        if (role == Qt::AccessibleDescriptionRole && entry.is_file_result()) {
            const auto directory = QDir::toNativeSeparators(QFileInfo(entry.path).absolutePath());
            return entry.reveal_only() ? entry.match_detail + " · " + directory : directory;
        }
        if (entry.type == search_entry::kind::application &&
            (role == Qt::AccessibleDescriptionRole || role == LibraryModel::running_role)) {
            const auto row = library.row_for_id(entry.application_id);
            if (role == LibraryModel::running_role)
                return row >= 0 && library.at(row).running;
            if (row >= 0)
                return library.index(row, 2).data();
            return QCoreApplication::translate("Fora.Deck", "Application");
        }
        if (role == LibraryModel::tags_role)
            return entry.tags;
        if (role == LibraryModel::favorite_role)
            return entry.favorite;
        if (role == LibraryModel::available_role)
            return entry.available && entry.type != search_entry::kind::message;
        if (role == Qt::DecorationRole && index.column() == 0)
            return file_icon(entry);
        if (role == Qt::ToolTipRole)
            return (entry.path.isEmpty() ? entry.title : QDir::toNativeSeparators(entry.path)) +
                   (entry.match_detail.isEmpty() ? QString{} : '\n' + entry.match_detail) +
                   (entry.available ? QString{}
                                    : '\n' + QCoreApplication::translate("Fora.Deck", "Source or file unavailable"));
        return {};
    }
    Qt::ItemFlags flags(const QModelIndex &index) const override {
        if (!index.isValid() || index.row() < 0 || index.row() >= entries.size() ||
            entries[index.row()].type == search_entry::kind::message)
            return Qt::NoItemFlags;
        auto flags = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
        if (entries[index.row()].is_file() && entries[index.row()].available)
            flags |= Qt::ItemIsDragEnabled;
        return flags;
    }
    Qt::DropActions supportedDragActions() const override { return Qt::CopyAction; }
    QStringList mimeTypes() const override { return {QStringLiteral("text/uri-list")}; }
    QMimeData *mimeData(const QModelIndexList &indexes) const override {
        // A selected row contributes one index per visible column. Never include a neighboring row.
        if (indexes.isEmpty())
            return nullptr;
        const auto row = indexes.first().row();
        if (row < 0 || row >= entries.size() || !entries[row].is_file() ||
            std::ranges::any_of(indexes,
                                [&](const auto &index) { return index.model() != this || index.row() != row; }))
            return nullptr;
        return search_preview::file_data(service, entries[row]);
    }
    bool setData(const QModelIndex &index, const QVariant &value, const int role) override {
        if (role != LibraryModel::favorite_role || !index.isValid() || index.row() < 0 ||
            index.row() >= entries.size() || !favorite_changed)
            return false;
        favorite_changed(entries[index.row()], value.toBool());
        return true;
    }
    void replace(QVector<search_entry> value) {
        library.retry_file_icons();
        beginResetModel();
        entries = std::move(value);
        endResetModel();
    }
};

int search_results::layout_message(QPainter *painter, const QFont &font, const QRect &area, QString text) {
    // Prefer whole words, but let a single long tag or path break inside the viewport.
    QTextLayout layout(text.replace('\n', QChar::LineSeparator), font);
    QTextOption options;
    options.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    layout.setTextOption(options);
    layout.beginLayout();
    qreal height = 0;
    for (auto line = layout.createLine(); line.isValid(); line = layout.createLine()) {
        line.setLineWidth(qMax(1, area.width()));
        line.setPosition({0, height});
        height += line.height();
    }
    layout.endLayout();
    if (painter)
        layout.draw(painter, QPointF(area.left(), area.top() + qMax<qreal>(0, (area.height() - height) / 2)));
    return qCeil(height);
}

namespace {
// OCR often places unrelated window controls directly below a match. Keep them in the preview
// while the list and its copy action show the lines containing the highlighted words.
qsizetype ocr_lines_end(const search_entry &entry) {
    if (entry.highlights.isEmpty() || !ContentWorker::supports_image(entry.extension))
        return -1;
    const auto [last, length] = entry.highlights.constLast();
    const auto first = entry.highlights.constFirst().first;
    if (first < 0 || last < first || length <= 0 || length > entry.context.size() - last)
        return -1;
    const auto end = entry.context.indexOf('\n', qsizetype(last) + length);
    return end < 0 ? entry.context.size() : end;
}
}

QIcon search_results::decoration(const QModelIndex &index, bool selected, const QColor &text_color) {
    if (selected) {
        const auto *model = dynamic_cast<const SearchResultModel *>(index.model());
        if (model && index.row() >= 0 && index.row() < model->entries.size()) {
            const auto &entry = model->entries.at(index.row());
            if (entry.reveal_only())
                return appearance::icon(entry.indexed_directory ? "folder" : "file", text_color,
                                        appearance::icon_state::item_selected);
        }
    }
    return qvariant_cast<QIcon>(index.data(Qt::DecorationRole));
}

namespace {
std::pair<QString, bool> result_folder(const search_entry &entry, const QVector<search_entry> &entries) {
    const auto parent = QFileInfo(entry.path).path();
    auto start = parent.lastIndexOf('/') + 1;
    bool duplicate = false;
    // Two projects can both contain "src/main.cpp". Show just enough of each parent to tell them apart.
    for (const auto &other : entries) {
        if (!other.is_file_result() || other.title != entry.title || other.path == entry.path)
            continue;
        duplicate = true;
        const auto sibling = QFileInfo(other.path).path();
        while (start > 0 && sibling.endsWith(QStringView(parent).mid(start - 1)))
            start = start > 1 ? parent.lastIndexOf('/', start - 2) + 1 : 0;
    }
    return {QDir::toNativeSeparators(start < parent.size() ? parent.mid(start) : parent), duplicate};
}
}

bool search_results::paint_match(QPainter &painter, const QModelIndex &index, const QRect &area,
                                 const QPalette &palette, const QColor &secondary) {
    const auto *model = dynamic_cast<const SearchResultModel *>(index.model());
    if (!model || index.row() < 0 || index.row() >= model->entries.size())
        return false;
    const auto &entry = model->entries[index.row()];
    if (entry.match_detail.isEmpty())
        return false;
    painter.save();
    painter.setClipRect(area, Qt::IntersectClip);
    auto content = entry.context.isEmpty() ? entry.excerpt : entry.context;
    if (const auto end = ocr_lines_end(entry); end >= 0)
        content.truncate(end);
    auto small = painter.font();
    small.setPixelSize(qMax(12, qRound(painter.fontMetrics().height() * 0.72)));
    const QFontMetrics caption(small);
    const auto width = area.width();
    const int top = area.center().y() - (painter.fontMetrics().height() + caption.height()) / 2;
    QRect heading(area.left(), top, width, painter.fontMetrics().height());
    QString secondary_location;
    if (entry.reveal_only()) {
        painter.drawText(heading, Qt::AlignVCenter,
                         painter.fontMetrics().elidedText(entry.title, Qt::ElideMiddle, width));
        painter.setFont(small);
        painter.setPen(secondary);
        const auto location = QDir::toNativeSeparators(QFileInfo(entry.path).absolutePath());
        painter.drawText(QRect(area.left(), heading.bottom() + 2, width, caption.height()), Qt::AlignVCenter,
                         caption.elidedText(location, Qt::ElideMiddle, width));
        painter.restore();
        return true;
    }
    if (content.isEmpty()) {
        painter.drawText(heading, Qt::AlignVCenter,
                         painter.fontMetrics().elidedText(entry.match_detail, Qt::ElideRight, width));
    } else {
        const auto location = entry.location_label;
        const auto label_width = caption.horizontalAdvance(location);
        const auto metrics = painter.fontMetrics();
        const int hit = entry.highlights.isEmpty() ? 0 : qBound(0, entry.highlights.first().first, int(content.size()));
        // In a narrow column the words after an error code are often the only difference between rows.
        // Leave that line intact and put the location on the second line when the two would collide.
        const int suffix_width = metrics.horizontalAdvance(content.mid(hit, 24).section('\n', 0, 0));
        if (!location.isEmpty() && label_width < width / 3 && suffix_width + label_width + 16 <= width) {
            painter.save();
            painter.setFont(small);
            painter.setPen(secondary);
            painter.drawText(heading, Qt::AlignVCenter | Qt::AlignRight, location);
            painter.restore();
            heading.adjust(0, 0, -label_width - 10, 0);
        } else if (label_width < width / 2)
            secondary_location = location;
        int start = hit;
        const int budget = qMin(heading.width() / 3, qMax(0, heading.width() - suffix_width - 6));
        while (start > 0 && content.at(start - 1) != '\n' &&
               metrics.horizontalAdvance(content.mid(start - 1, hit - start + 1)) <= budget)
            --start;
        if (start > 0 && start < hit && !content.at(start - 1).isSpace()) {
            while (start < hit && !content.at(start).isSpace())
                ++start;
        }
        while (start < hit && content.at(start).isSpace())
            ++start;
        auto line = content.mid(start).replace('\t', ' ').replace('\r', ' ').replace('\n', ' ');
        // Reserve a little space for the thicker glyphs in the highlighted term.
        line = metrics.elidedText(line, Qt::ElideRight, qMax(0, heading.width() - 6));
        QTextLayout layout(line, painter.font());
        QList<QTextLayout::FormatRange> marks;
        for (const auto &[position, length] : entry.highlights) {
            if (position < start || position - start >= line.size())
                continue;
            QTextLayout::FormatRange range;
            range.start = position - start;
            range.length = qMin(length, static_cast<int>(line.size()) - range.start);
            range.format.setForeground(palette.brush(QPalette::Link));
            range.format.setFontWeight(QFont::Bold);
            range.format.setFontUnderline(true);
            marks.append(range);
        }
        layout.setFormats(marks);
        layout.beginLayout();
        auto row = layout.createLine();
        if (row.isValid())
            row.setNumColumns(static_cast<int>(line.size()));
        layout.endLayout();
        layout.draw(&painter, heading.topLeft(), {}, heading);
    }
    const auto folder = model->columnCount() == 1 ? result_folder(entry, model->entries).first
                                                  : QFileInfo(entry.path).absoluteDir().dirName();
    const auto time = entry.modified > 0 ? QLocale{}.toString(QDateTime::fromMSecsSinceEpoch(entry.modified).time(),
                                                              QLocale::ShortFormat)
                                         : QString{};
    // Keep the extension and the distinguishing suffix of long generated screenshot names.
    const auto suffix = time.isEmpty() ? QString{} : " · " + time;
    const auto divider = QStringLiteral(" · ");
    const auto folder_text = caption.elidedText(folder, Qt::ElideMiddle, qMax(0, width / 4));
    auto tail = divider + folder_text + (secondary_location.isEmpty() ? suffix : divider + secondary_location);
    if (caption.horizontalAdvance(tail) > width / 2)
        tail = divider + (secondary_location.isEmpty() ? folder_text : secondary_location);
    const auto detail =
        caption.elidedText(entry.title, Qt::ElideMiddle, qMax(0, width - caption.horizontalAdvance(tail))) + tail;
    painter.setFont(small);
    painter.setPen(secondary);
    painter.drawText(QRect(area.left(), heading.bottom() + 2, width, caption.height()), Qt::AlignVCenter, detail);
    painter.restore();
    return true;
}

namespace {
constexpr int quick_row_height = 64;
using foradeck::plugin_api::contrast;

QColor row_surface(const QColor &base, const QColor &fill) {
    const auto mix = [alpha = fill.alpha()](int background, int foreground) {
        return (background * (255 - alpha) + foreground * alpha + 127) / 255;
    };
    return {mix(base.red(), fill.red()), mix(base.green(), fill.green()), mix(base.blue(), fill.blue())};
}

QString quick_file_detail(const search_entry &entry, const QSize &image_size, const QVector<search_entry> &entries) {
    if (!entry.available)
        return QCoreApplication::translate("Fora.Deck", "Source or file unavailable");
    if (entry.type == search_entry::kind::open_folder)
        return QFileInfo(entry.path).fileName();
    const auto [folder, duplicate] = result_folder(entry, entries);
    if (entry.reveal_only())
        return entry.match_detail + " · " + folder;
    if (!entry.is_file() || entry.size < 0)
        return folder;
    const auto size = QLocale{}.formattedDataSize(entry.size, 1, QLocale::DataSizeTraditionalFormat);
    if (!image_size.isEmpty() && !duplicate)
        return QStringLiteral("%1 × %2 · %3").arg(image_size.width()).arg(image_size.height()).arg(size);
    return size + " · " + folder;
}

class SearchDelegate : public QStyledItemDelegate {
    DesktopService &service;
    bool compact;
    mutable QFont badge_font;
    mutable int badge_text_width = 0;

    int shortcut_width(const QFont &font) const {
        if (badge_text_width == 0 || badge_font != font) {
            badge_font = font;
            badge_text_width = 0;
            const QFontMetrics metrics(font);
            for (int digit = 0; digit < 10; ++digit)
                badge_text_width =
                    qMax(badge_text_width,
                         metrics.horizontalAdvance(
                             QKeySequence(Qt::ALT | (Qt::Key_0 + digit)).toString(QKeySequence::NativeText)));
        }
        return badge_text_width;
    }

public:
    SearchDelegate(DesktopService &service, const bool compact, QObject *const parent)
        : QStyledItemDelegate(parent), service(service), compact(compact) {}
    QSize sizeHint(const QStyleOptionViewItem &, const QModelIndex &index) const override {
        if (index.isValid() && index.flags() == Qt::NoItemFlags)
            return index.data(Qt::SizeHintRole).toSize();
        return {0, appearance::scaled(service.settings, compact ? quick_row_height : 60)};
    }
    void paint(QPainter *const painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        const auto *model = static_cast<const SearchResultModel *>(index.model());
        const auto &entry = model->entries[index.row()];
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        const auto area = option.rect.adjusted(2, 2, -2, -2);
        const auto radius = appearance::scaled(service.settings, compact ? 11 : 8);
        const auto theme = option.widget ? PluginPresentation::widget_palette(*option.widget) : QJsonObject{};
        const bool selected = option.state & QStyle::State_Selected;
        const bool hovered = option.state & QStyle::State_MouseOver;
        const QColor themed_text(theme.value(selected ? "accentText" : "text").toString());
        const QColor accent(theme.value("accent").toString());
        const QColor marker(theme.value("selectionMarker").toString());
        const auto stripe = marker.isValid()        ? marker
                            : themed_text.isValid() ? themed_text
                                                    : option.palette.color(QPalette::Link);
        auto title_color = themed_text.isValid() ? themed_text
                                                 : option.palette.color(entry.type == search_entry::kind::message
                                                                            ? QPalette::PlaceholderText
                                                                            : QPalette::Text);
        const QColor muted(theme.value("mutedText").toString());
        auto secondary = compact && !selected && muted.isValid() ? muted
                         : themed_text.isValid()                 ? themed_text
                                                                 : option.palette.color(QPalette::PlaceholderText);
        QColor surface;
        if (compact) {
            surface = accent.isValid() ? QColor(theme.value("background").toString())
                                       : QApplication::palette().color(QPalette::Base);
            if (selected || (hovered && (option.state & QStyle::State_Enabled))) {
                auto fill = accent;
                if (!selected) {
                    fill = title_color;
                    fill.setAlpha(18);
                } else if (!fill.isValid()) {
                    fill = option.palette.color(QPalette::Link);
                    fill.setAlpha(surface.lightness() < 128 ? 42 : 28);
                }
                QPainterPath shape;
                shape.addRoundedRect(area, radius, radius);
                painter->fillPath(shape, fill);
                if (selected) {
                    painter->save();
                    painter->setClipPath(shape, Qt::IntersectClip);
                    painter->fillRect(
                        QRect(area.topLeft(), QSize(appearance::scaled(service.settings, 4), area.height())), stripe);
                    painter->restore();
                }
                // Plugin contrast is checked against the plain surface, not the hover tint.
                surface = row_surface(surface, fill);
                if (contrast(title_color, surface) < 4.5)
                    title_color = contrast(Qt::white, surface) > contrast(Qt::black, surface) ? Qt::white : Qt::black;
                if (contrast(secondary, surface) < 4.5)
                    secondary = title_color;
            }
        } else if (selected) {
            auto selection_palette = option.palette;
            if (themed_text.isValid())
                selection_palette.setColor(QPalette::Link, stripe);
            appearance::paint_selection(*painter, area, selection_palette, radius,
                                        option.state & QStyle::State_HasFocus);
        } else if (hovered) {
            painter->setBrush(option.palette.alternateBase());
            painter->setPen(Qt::NoPen);
            painter->drawRoundedRect(area, radius, radius);
        }
        const auto icon_size = appearance::scaled(service.settings, compact ? 40 : 32);
        const auto gap = compact ? qMin(appearance::scaled(service.settings, 22), area.width() / 12) : 14;
        const QRect icon_rect(area.left() + gap, area.center().y() - icon_size / 2, icon_size, icon_size);
        const auto *icon_name =
            entry.type == search_entry::kind::application                                                    ? "app"
            : (entry.type == search_entry::kind::directory || entry.type == search_entry::kind::open_folder) ? "folder"
            : entry.type == search_entry::kind::calculation ? "calculator"
            : entry.type == search_entry::kind::workspace   ? "workspaces"
                                                            : "file";
        const bool active_icon = compact && selected && accent.isValid();
        auto icon = selected && entry.reveal_only()
                        ? search_results::decoration(index, true, title_color)
                        : appearance::icon(
                              icon_name, compact ? secondary : option.palette.color(QPalette::PlaceholderText),
                              active_icon ? appearance::icon_state::item_selected : appearance::icon_state::normal);
        QSize image_size;
        if (entry.type == search_entry::kind::workspace && option.widget) {
            const auto style = library_icon_style::workspace(service.settings, entry.workspace_id);
            const auto color = selected && themed_text.isValid() ? themed_text
                               : accent.isValid()                ? accent
                                                                 : option.palette.color(QPalette::Link);
            if (active_icon)
                icon = appearance::icon(style.symbol, title_color, appearance::icon_state::item_selected);
            else
                icon = compact && style.hue < 0 ? appearance::icon(style.symbol, color) : style.icon(*option.widget);
        } else if (entry.type == search_entry::kind::application) {
            // Reuse the model's asynchronous icon cache; painting never touches the disk.
            const auto row = service.model.row_for_id(entry.application_id);
            if (row >= 0) {
                const auto cached = service.model.data(service.model.index(row, 0), Qt::DecorationRole).value<QIcon>();
                if (!cached.isNull())
                    icon = cached;
            }
        } else if (entry.is_file()) {
            icon = model->file_icon(entry, &image_size);
        }
        if (entry.type != search_entry::kind::message) {
            painter->setRenderHint(QPainter::SmoothPixmapTransform);
            icon.paint(painter, icon_rect);
        }
        auto title_font = option.font;
        if (compact && entry.type != search_entry::kind::message) {
            title_font.setPixelSize(appearance::scaled(service.settings, 17));
            title_font.setWeight(QFont::DemiBold);
        }
        painter->setFont(title_font);
        painter->setPen(title_color);
        auto text_rect = area.adjusted(icon_size + 2 * gap, 0, -gap, 0);
        if (compact && index.row() < 10 && entry.type != search_entry::kind::message) {
            const auto shortcut = QKeySequence(Qt::ALT | (index.row() == 9 ? Qt::Key_0 : Qt::Key_1 + index.row()))
                                      .toString(QKeySequence::NativeText);
            auto shortcut_font = option.font;
            shortcut_font.setPixelSize(appearance::scaled(service.settings, 12));
            const QFontMetrics metrics(shortcut_font);
            const auto padding = appearance::scaled(service.settings, 7);
            const auto height = metrics.height() + padding;
            const auto width = shortcut_width(shortcut_font) + 2 * padding;
            const QRect shortcut_rect(text_rect.right() - width + 1, text_rect.center().y() - height / 2, width,
                                      height);
            const auto badge_palette = QApplication::palette();
            const auto badge_surface =
                accent.isValid() ? QColor(theme.value("surface").toString()) : badge_palette.color(QPalette::Button);
            const auto badge_text = accent.isValid() ? QColor(theme.value("text").toString())
                                                     : badge_palette.color(QPalette::PlaceholderText);
            // A plugin can legitimately give background and surface the same color.
            QColor outline(theme.value("outline").toString());
            if (!outline.isValid()) {
                outline = badge_text;
                outline.setAlpha(72);
            }
            painter->setPen(contrast(badge_surface, surface) < 1.5 ? QPen(outline) : QPen(Qt::NoPen));
            painter->setBrush(badge_surface);
            painter->drawRoundedRect(shortcut_rect, 5, 5);
            painter->setFont(shortcut_font);
            painter->setPen(badge_text);
            painter->drawText(shortcut_rect, Qt::AlignCenter, shortcut);
            text_rect.setRight(shortcut_rect.left() - appearance::scaled(service.settings, 16));
            painter->setFont(title_font);
            painter->setPen(title_color);
        }
        auto match_palette = option.palette;
        if (compact && !entry.highlights.isEmpty()) {
            // A selected row can have the same color as Link. Retain the bold underline with readable ink.
            const auto ink = accent.isValid() ? accent : option.palette.color(QPalette::Link);
            match_palette.setColor(QPalette::Link, contrast(ink, surface) >= 4.5 ? ink : title_color);
        }
        if ((!compact || (entry.available && !entry.reveal_only())) &&
            search_results::paint_match(*painter, index, text_rect, match_palette, secondary)) {
            painter->restore();
            return;
        }
        const auto calculation = compact && entry.type == search_entry::kind::calculation && !entry.context.isEmpty();
        const auto title = calculation ? entry.context : compact ? entry.title : index.data().toString();
        const auto detail = calculation                                   ? entry.title
                            : entry.type == search_entry::kind::workspace ? entry.path
                            : !compact                                    ? QDir::toNativeSeparators(entry.path)
                            : entry.is_file_result() ? quick_file_detail(entry, image_size, model->entries)
                                                     : index.data(Qt::AccessibleDescriptionRole).toString();
        const auto elide = compact && entry.is_file_result() ? Qt::ElideMiddle : Qt::ElideRight;
        const auto metrics = painter->fontMetrics();
        if (!detail.isEmpty() && detail != title) {
            const auto title_rect = text_rect.adjusted(0, 0, 0, -text_rect.height() / 2);
            painter->drawText(title_rect, Qt::AlignBottom | Qt::AlignLeft,
                              metrics.elidedText(title, elide, title_rect.width()));
            auto detail_font = option.font;
            detail_font.setPixelSize(appearance::scaled(service.settings, compact ? 13 : 12));
            painter->setFont(detail_font);
            auto path_rect = text_rect.adjusted(0, text_rect.height() / 2 + 2, 0, 0);
            if (compact && index.data(LibraryModel::running_role).toBool()) {
                const int dot = appearance::scaled(service.settings, 9);
                painter->setPen(Qt::NoPen);
                const QColor green(surface.lightness() < 128 ? "#7CCDA6" : "#237A55");
                painter->setBrush(contrast(green, surface) >= 3.0 ? green : secondary);
                painter->drawEllipse(
                    QRect(path_rect.left(), path_rect.top() + (painter->fontMetrics().height() - dot) / 2, dot, dot));
                path_rect.adjust(appearance::scaled(service.settings, 15), 0, 0, 0);
            }
            painter->setPen(secondary);
            painter->drawText(path_rect, Qt::AlignTop | Qt::AlignLeft,
                              QFontMetrics(detail_font).elidedText(detail, Qt::ElideMiddle, path_rect.width()));
        } else if (entry.type == search_entry::kind::message) {
            search_results::layout_message(painter, option.font, area.adjusted(14, 0, -14, 0), entry.title);
        } else {
            painter->drawText(text_rect, Qt::AlignVCenter | Qt::AlignLeft,
                              metrics.elidedText(title, elide, text_rect.width()));
        }
        painter->restore();
    }
};
}

SearchResults::SearchResults(DesktopService &service, QLineEdit &input, const bool compact, QWidget *const parent,
                             const bool file_workspace)
    : QTreeView(parent), service(service), input(input), compact(compact), file_workspace(file_workspace),
      results(new SearchResultModel(!file_workspace, service, this)) {
    setObjectName("search_results");
    file_delay.setSingleShot(true);
    file_delay.setInterval(100);
    connect(&file_delay, &QTimer::timeout, this, &SearchResults::update_files);
    setAccessibleName(QCoreApplication::translate("Fora.Deck", "Search results"));
    setModel(results);
    connect(selectionModel(), &QItemSelectionModel::currentChanged, this, &SearchResults::sync_file_selection);
    results->favorite_changed = [this](const search_entry &entry, const bool favorite) {
        if (!isEnabled() || this->service.profile_busy() || this->service.restart_required() ||
            (!entry.is_file() && !entry.reveal_only()))
            return;
        this->service.files->update_metadata(entry.path, this->service.files->tags_for(entry.path), favorite);
    };
    setItemDelegate(new SearchDelegate(service, compact, this));
    setRootIsDecorated(false);
    setUniformRowHeights(true);
    setAllColumnsShowFocus(true);
    setSelectionBehavior(QAbstractItemView::SelectRows);
    setDragDropMode(QAbstractItemView::DragOnly);
    setDefaultDropAction(Qt::CopyAction);
    setHeaderHidden(!file_workspace);
    header()->setStretchLastSection(false);
    header()->setSectionResizeMode(0, QHeaderView::Stretch);
    if (file_workspace) {
        for (int column = 1; column < 5; ++column)
            header()->setSectionResizeMode(column, QHeaderView::Interactive);
        header()->resizeSection(1, appearance::scaled(service.settings, 220));
        header()->resizeSection(2, appearance::scaled(service.settings, 260));
        header()->setSectionsClickable(true);
        connect(header(), &QHeaderView::sectionClicked, this, [this](const int column) {
            if (column < 4)
                emit sort_requested(column == 0 ? 1 : column == 1 ? 4 : column == 2 ? 5 : 6);
        });
    }
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    setEditTriggers(QAbstractItemView::NoEditTriggers);
    setFocusPolicy(compact ? Qt::NoFocus : Qt::StrongFocus);
    setMouseTracking(true);
    setFrameShape(QFrame::NoFrame);
    input.installEventFilter(this);
    if (compact || file_workspace) {
        sample_action = compact ? new QAction(appearance::icon("image"), QString{}, &input)
                                : input.addAction(appearance::icon("image"), QLineEdit::TrailingPosition);
        sample_action->setObjectName("search_by_image");
        sample_action->setText(QCoreApplication::translate("Fora.Deck", "Choose sample image"));
        sample_action->setVisible(false);
        connect(sample_action, &QAction::triggered, this, [this] {
            if (!sample.path.isEmpty()) {
                reset_sample(true);
                return;
            }
            const auto path = QFileDialog::getOpenFileName(
                this, sample_action->text(), {},
                "Images (*.jpg *.jpeg *.png *.bmp *.gif *.webp *.tiff *.tif *.avif *.heic *.heif)");
            if (!path.isEmpty())
                find_similar(path, true);
        });
    }
    connect(&input, &QLineEdit::textChanged, this, [this] { update_query(true); });
    connect(this, &QTreeView::clicked, this, [this](const QModelIndex &index) {
        if (this->compact)
            activate_current();
        else if (index.column() == 0 &&
                 viewport()->mapFromGlobal(QCursor::pos()).x() < appearance::scaled(this->service.settings, 36))
            toggle_favorite();
    });
    connect(this, &QTreeView::activated, this, [this] {
        if (!this->compact)
            activate_current();
    });
    setContextMenuPolicy(Qt::CustomContextMenu);
    connect(this, &QWidget::customContextMenuRequested, this, [this](const QPoint &position) {
        const auto index = indexAt(position);
        if (index.isValid()) {
            setCurrentIndex(index);
            show_actions();
        }
    });
    connect(&service.model, &QAbstractItemModel::dataChanged, viewport(), qOverload<>(&QWidget::update));
    connect(&service, &DesktopService::catalog_changed, this, [this] {
        // Application edits must not clear the last file query while the library is in application mode.
        if (!search_active || this->file_workspace)
            return;
        if (this->compact && this->input.text().trimmed().startsWith('@')) {
            update_query();
            return;
        }
        if (files_enabled && (!mixed || has_sample()))
            return;
        if (special) {
            update_query();
            return;
        }
        application_entries.clear();
        if (this->compact)
            update_applications();
        update_entries(rendered_file_query != current_file_query());
    });
    connect(&service, &DesktopService::operation_changed, this, [this](const operation_result &result) {
        if (files_enabled && result.operation == "history" && result.state == operation_state::completed)
            update_query();
    });
    connect(&service, &DesktopService::profile_state_changed, this,
            [this] { setEnabled(!this->service.profile_busy() && !this->service.restart_required()); });
    connect(&service, &DesktopService::appearance_changed, this, [this] { update_query(); });
    connect(&service, &DesktopService::workspace_icon_changed, viewport(), qOverload<>(&QWidget::update));
    connect(&service, &DesktopService::application_launch_finished, this,
            [this](qint64, const operation_result &result) {
                if (pending_launch && pending_launch == result.id) {
                    pending_launch = 0;
                    if (result.state == operation_state::completed)
                        emit application_activated();
                }
            });
    connect(&path_watcher, &QFutureWatcher<QVector<search_entry>>::finished, this, [this] {
        path_busy = false;
        if (active_generation == generation->load() && special && search_query::is_path(this->input.text())) {
            auto entries = path_watcher.result();
            if (this->file_workspace)
                rendered_file_query = current_file_query();
            for (auto &entry : entries) {
                entry.tags = this->service.files->tags_for(entry.path);
                entry.favorite = this->service.files->is_favorite(entry.path);
            }
            replace_entries(std::move(entries));
        }
        if (!pending_path.isEmpty())
            read_path();
    });
    const auto refresh_index = [this] {
        // Keep the current rows and selection while replacing any query that read the unfinished index.
        if (search_active && files_enabled && !special && !file_delay.isActive()) {
            ++*generation;
            update_files();
        }
    };
    connect(service.files, &FileManager::index_refreshed, this, refresh_index);
    connect(service.files, &FileManager::content_index_changed, this, refresh_index);
    connect(service.files, &FileManager::content_status_changed, this, [this] {
        if (search_active && files_enabled && !special && !file_delay.isActive() &&
            rendered_file_query == current_file_query() && file_matches.isEmpty())
            update_entries(false);
    });
    connect(service.files, &FileManager::configuration_changed, this, &SearchResults::invalidate_content);
    connect(service.files, &FileManager::configuration_changed, this, &SearchResults::configure_files);
    connect(&service, &DesktopService::collection_changed, this, [this] {
        if (!this->file_workspace)
            return;
        rendered_file_query.reset();
        file_matches.clear();
        update_query();
    });
    connect(&service, &DesktopService::file_target_changed, this, [this] {
        if (this->compact)
            return;
        invalidate_content();
        if (files_enabled && search_active) {
            file_matches.clear();
            update_query();
        }
    });
    connect(service.files, &FileManager::changed, this, [this] {
        ++*generation;
        // A favorite, tag or saved-link edit can refresh the same query without losing its selected row.
        if (search_active && files_enabled && !showing_recent() && rendered_file_query == current_file_query()) {
            if (special) {
                update_query();
                return;
            }
            if (action_menu)
                action_menu->close();
            file_delay.stop();
            update_files();
            return;
        }
        file_matches.clear();
        rendered_file_query.reset();
        if (showing_recent() && search_active)
            update_query();
        else
            QTimer::singleShot(0, this, [this] { update_query(); });
    });
    if (!compact)
        connect(&service, &DesktopService::navigation_changed, this, &SearchResults::configure_files);
    configure_files();
}

void SearchResults::invalidate_content() {
    // Applying a folder can switch sources before the navigation signal. Keep its query, even if blank.
    reset_sample(!file_workspace || !service.active_collection());
    rendered_file_query.reset();
    if (action_menu)
        action_menu->close();
    // A source-only rule can show filenames without an excerpt. Clear those too on revocation.
    if (!file_matches.isEmpty()) {
        file_matches.clear();
        if (files_enabled && !special)
            replace_entries({});
    }
}

file_search_target SearchResults::file_target() const {
    return compact ? quick_source : service.file_target();
}

void SearchResults::configure_files() {
    if (compact) {
        // A temporary source must never replace a library filter or survive reopening the overlay.
        if (!search_active || !service.files->is_enabled()) {
            quick_scope = quick_mode::all;
            quick_source = file_search_target::everywhere;
        }
        files_enabled = service.files->is_enabled() && quick_scope != quick_mode::applications;
        mixed = files_enabled && quick_scope == quick_mode::all;
        file_matches.clear();
        rendered_file_query.reset();
        emit mode_changed();
    } else
        files_enabled = file_workspace && service.file_search_active();
    update_query();
}

void SearchResults::set_quick_mode(quick_mode mode) {
    if (!compact)
        return;
    if (quick_scope != mode) {
        reset_sample(true);
        quick_scope = mode;
        quick_source = file_search_target::everywhere;
        configure_files();
    }
    input.setFocus(Qt::ShortcutFocusReason);
}

void SearchResults::set_quick_target(file_search_target target) {
    if (!compact) {
        service.set_file_target(target);
        return;
    }
    if (files_only() && quick_source == target)
        return;
    reset_sample(true);
    quick_scope = quick_mode::files;
    quick_source = target;
    configure_files();
}

void SearchResults::apply_quick_mode() {
    if (!compact)
        return;
    const auto row = currentIndex().row();
    const auto type =
        row >= 0 && row < results->entries.size() ? results->entries[row].type : search_entry::kind::message;
    const bool application = mixed && type == search_entry::kind::application;
    const bool file = mixed && row >= 0 && row < results->entries.size() && results->entries.at(row).is_file_result();
    // While file results are pending, never hand a combined query to a stale library source.
    if (mixed && !service.active_collection() && !has_sample() && !file && !application &&
        (special || input.text().trimmed().isEmpty()))
        return;
    const auto files = files_enabled && !application;
    const auto target = mixed ? file_search_target::everywhere : file_target();
    // Cancel overlay work before handing the query to the library's shared file worker.
    set_search_active(false);
    service.set_searching_files(files);
    if (files)
        service.set_file_target(target);
}

bool SearchResults::showing_recent() const {
    return compact && files_enabled && sample.path.isEmpty() && input.text().trimmed().isEmpty() &&
           (quick_source == file_search_target::everywhere || quick_source == file_search_target::names);
}

SearchResults::~SearchResults() {
    file_delay.stop();
    ++*generation;
}

void SearchResults::reset_sample(bool restore) {
    if (!has_sample())
        return;
    sample = {};
    sample_action->setIcon(appearance::icon("image"));
    sample_action->setText(QCoreApplication::translate("Fora.Deck", "Choose sample image"));
    const auto text = previous_text;
    previous_text.clear();
    emit sample_changed();
    if (restore) {
        input.setText(text);
        update_query();
    }
}

void SearchResults::find_similar(const QString &path, bool external) {
    if (!sample_action || !files_enabled || !service.files->content_available())
        return;
    const auto key = FileManager::saved_path_identity(path);
    const QFileInfo original(key);
    if (!ContentWorker::supports_image(original.suffix().toLower()) || !original.isFile())
        return;
    set_file_query(query_without_sample(), {key, original.size(), original.lastModified().toMSecsSinceEpoch(), external,
                                            FileManager::file_revision(key)});
}

void SearchResults::set_file_query(const QString &text, const image_sample &image) {
    if (!image.path.isEmpty()) {
        const auto area = service.files->analysis_scope();
        const QFileInfo original(image.path);
        // Check the version picked in quick search before requesting a thumbnail in the library.
        if (sample_action && files_enabled && service.files->content_available() && area.features.photos &&
            (image.external || area.allows(image.path)) && original.isFile() && original.size() == image.size &&
            original.lastModified().toMSecsSinceEpoch() == image.modified && image.revision &&
            FileManager::file_revision(image.path) == image.revision) {
            if (file_workspace)
                service.leave_collection();
            previous_text = text;
            sample = image;
            sample_action->setIcon(service.model.file_icon(sample.path, sample.modified, sample.size, sample.revision));
            sample_action->setText(QCoreApplication::translate("Fora.Deck", "Remove sample image"));
            input.clear();
            emit sample_changed();
            update_query();
            return;
        }
        service.notify(
            QCoreApplication::translate("Fora.Deck", "This file changed or is unavailable. Search again to check it."));
    }
    reset_sample(false);
    input.setText(text);
    update_query();
}

void SearchResults::sync_file_selection(const QModelIndex &index) {
    if (!file_workspace || !service.file_search_active())
        return;
    const auto row = index.row();
    const auto *entry = row >= 0 && row < results->entries.size() ? &results->entries[row] : nullptr;
    service.select_file(
        entry && (entry->type == search_entry::kind::file || entry->type == search_entry::kind::working_file)
            ? entry->path
            : QString{},
        entry ? entry->volume_root : QString{}, entry ? entry->volume_device : QString{},
        entry ? entry->match_detail : QString{}, entry ? entry->size : -1, entry ? entry->modified : 0,
        entry ? entry->revision : 0);
}

search_entry SearchResults::selected_file_entry() const {
    const auto row = currentIndex().row();
    return row >= 0 && row < results->entries.size() && results->entries[row].is_file() ? results->entries[row]
                                                                                        : search_entry{};
}

bool SearchResults::reveals_selection() const {
    const auto row = currentIndex().row();
    return row >= 0 && row < results->entries.size() && results->entries.at(row).reveal_only();
}

void SearchResults::show_preview() {
    if (preview) {
        preview->raise();
        return;
    }
    const auto entry = selected_file_entry();
    if (entry.path.isEmpty())
        return;
    preview = search_preview::open(service, entry, this);
    if (preview)
        connect(preview, &QDialog::finished, this, [this] {
            preview = nullptr;
            input.setFocus(Qt::ShortcutFocusReason);
        });
}

QWidget *SearchResults::action_bar(QWidget *parent) {
    using namespace ui_helpers;
    auto *bar = new QWidget(parent);
    bar->setObjectName("result_actions");
    auto *row = new AdaptiveToolbar;
    bar->setLayout(row);
    const auto add = [this, row](const char *name, const QString &caption, const auto &handler) {
        auto *action = button(caption, "quiet");
        action->setObjectName(name);
        row->addWidget(action);
        connect(action, &QPushButton::clicked, this, handler);
        return action;
    };
    const auto offer_ocr = [this] {
        return rendered_file_query && service.can_offer_ocr(rendered_file_query->target) &&
               (!input.text().contains('#') ||
                SearchQuery(input.text()).tag_hint(service.files->tag_names()).isEmpty());
    };
    const auto offer_model = [this] {
        return source_query || (has_sample() && (!ContentWorker::available() || !service.files->models()->installed()));
    };
    auto *setup = add("setup_empty_search", QCoreApplication::translate("Fora.Deck", "Connect a folder"),
                      [this, offer_ocr, offer_model] {
                          if (offer_model())
                              emit service.smart_search_settings_requested();
                          else
                              service.setup_file_search(this, offer_ocr());
                      });
    const auto refresh_setup = [this, setup, offer_model, offer_ocr] {
        const bool empty = files_enabled && !special && !filter_issue && rendered_file_query == current_file_query() &&
                           (!input.text().trimmed().isEmpty() || offer_model()) && result_count() == 0;
        if (empty)
            setup->setText(offer_model() ? QCoreApplication::translate("Fora.Deck", "Smart search")
                           : offer_ocr() ? QCoreApplication::translate("Fora.Deck", "Enable OCR for this folder…")
                                         : QCoreApplication::translate("Fora.Deck", "Connect a folder"));
        setup->setVisible(empty);
        return empty;
    };
    if (compact) {
        // The quick launcher's file actions are already on Tab and right-click.
        const auto refresh = [this, bar, refresh_setup] {
            bar->setVisible(refresh_setup());
            bar->setEnabled(!service.profile_busy() && !service.restart_required());
        };
        connect(this, &SearchResults::height_changed, bar, refresh);
        connect(&service, &DesktopService::profile_state_changed, bar, refresh);
        refresh();
        return bar;
    }
    auto *inspect =
        add("preview_file", QCoreApplication::translate("SearchPreview", "Preview"), [this] { show_preview(); });
    auto *file = add("copy_file", QCoreApplication::translate("Fora.Deck", "Copy file"),
                     [this] { search_preview::copy_file(service, selected_file_entry()); });
    auto *excerpt = add("copy_excerpt", QCoreApplication::translate("Fora.Deck", "Copy excerpt"),
                        [this] { search_preview::copy_excerpt(service, selected_file_entry()); });
    auto *play = add("play_at", {}, [this] {
        const auto entry = selected_file_entry();
        search_preview::play_at(service, entry, entry.first_moment());
    });
    auto *copy_moment = add("copy_time", QCoreApplication::translate("Fora.Deck", "Copy time"), [this] {
        const auto entry = selected_file_entry();
        search_preview::copy_time(service, entry, entry.first_moment());
    });
    auto *attach = add("add_attachment", QCoreApplication::translate("Fora.Deck", "Add to attachments"),
                       [this] { search_preview::attach(service, selected_file_entry()); });
    const auto refresh = [=, this] {
        const auto *details = file_workspace ? window()->findChild<QWidget *>("details") : nullptr;
        const auto entry = selected_file_entry();
        const bool selected = !entry.path.isEmpty() && entry.available && (!details || !details->isVisible());
        const bool empty = refresh_setup();
        inspect->setVisible(selected);
        file->setVisible(selected);
        excerpt->setVisible(selected && !entry.excerpt.isEmpty());
        const auto moment = entry.first_moment();
        const bool playable = selected && moment >= 0 && content_video::can_seek();
        play->setVisible(playable);
        if (playable)
            play->setText(search_preview::play_label(moment));
        copy_moment->setVisible(selected && moment >= 0);
        attach->setVisible(selected);
        bar->setVisible(selected || empty);
        bar->setEnabled(!service.profile_busy() && !service.restart_required());
    };
    connect(this, &SearchResults::height_changed, bar, refresh);
    connect(this, &SearchResults::layout_changed, bar, refresh);
    connect(selectionModel(), &QItemSelectionModel::currentChanged, bar, refresh);
    connect(&service, &DesktopService::profile_state_changed, bar, refresh);
    refresh();
    return bar;
}

void SearchResults::replace_entries(QVector<search_entry> entries) {
    filter_issue = false;
    source_query = false;
    const int visible_rows = compact ? qBound(3, service.settings.value("search/overlay_rows", 5).toInt(), 10) : 5;
    // History fills spare slots on the initial screen. Pinned items remain scrollable beyond the visible rows.
    if (showing_recent() && entries.size() > visible_rows && entries.constFirst().favorite) {
        const auto first_recent = std::ranges::find(entries, false, &search_entry::favorite);
        entries.erase(std::max(entries.begin() + visible_rows, first_recent), entries.end());
    }
    if (entries.isEmpty() && !showing_recent() &&
        (special || files_enabled || (compact && !input.text().trimmed().isEmpty()))) {
        QString hint;
        auto tag_query = input.text();
        if (!special && files_enabled && (compact || service.collection_options().expressions)) {
            const auto expression = search_query::parse_file_expression(input.text());
            using enum search_query::file_field;
            source_query = current_file_query().target != file_search_target::names &&
                           (expression.describes(video) || expression.describes(audio) ||
                            expression.describes(document) || expression.describes(picture));
            const bool duplicates = expression.uses(duplicate);
            // The filter bar already explains the invalid token next to the input. Avoid repeating
            // it in the results or suggesting a new folder for an impossible intersection.
            if (!expression.valid() || expression.conflicting())
                hint = QCoreApplication::translate("Fora.Deck", "No results");
            else if (duplicates && !service.files->has_duplicate_check())
                hint = QCoreApplication::translate("FileFilters", "Check a connected folder for duplicates first.");
            else if (!search_query::suggest_file_filter(input.text(), input.cursorPosition()).value.isEmpty())
                hint = QCoreApplication::translate("Fora.Deck", "No results");
            filter_issue = duplicates || !hint.isEmpty();
            if (tag_query.contains('#')) {
                QStringList tags;
                for (const auto &condition : expression.filters)
                    if (condition.field == search_query::file_field::tag)
                        tags.append('#' + condition.value);
                tag_query = tags.join(' ');
            }
        }
        if (hint.isEmpty() && !special && tag_query.contains('#'))
            hint = SearchQuery(tag_query).tag_hint(files_enabled ? service.files->tag_names() : service.catalog().tags);
        if (hint.isEmpty() && !special && files_enabled) {
            const auto target = current_file_query().target;
            const bool specific_source =
                target != file_search_target::everywhere && target != file_search_target::names;
            if (!tag_query.contains('#') || specific_source)
                hint = service.empty_search_hint(target, input.text());
        }
        entries.append({search_entry::kind::message,
                        hint.isEmpty() ? QCoreApplication::translate("Fora.Deck", "No results") : hint,
                        {},
                        0});
    }
    const bool preserve_position =
        property("rendered_query").isValid() && property("rendered_query").toString() == input.text();
    auto *visible_view = active_view();
    const auto selected_visible = [this, visible_view] {
        return currentIndex().isValid() &&
               visible_view->viewport()->rect().intersects(visible_view->visualRect(currentIndex()));
    };
    const bool follow_selection = file_workspace && preserve_position && selected_visible();
    const auto top_index = visible_view->indexAt(QPoint(0, 0));
    const auto top_entry = top_index.isValid() ? results->entries[top_index.row()] : search_entry{};
    const auto top_offset = top_index.isValid() ? visible_view->visualRect(top_index).top() : 0;
    const auto scroll_position = visible_view->verticalScrollBar()->value();
    const auto previous_row = currentIndex().row();
    const auto previous = previous_row >= 0 ? results->entries[previous_row] : search_entry{};
    const auto same_entry = [](const search_entry &a, const search_entry &b) {
        if (a.type == search_entry::kind::workspace || b.type == search_entry::kind::workspace)
            return a.type == b.type && a.workspace_id == b.workspace_id;
        return a.type == b.type && a.path == b.path && a.application_id == b.application_id;
    };
    // Keep the keyboard target in its physical row when a slower content search enriches name matches.
    if (mixed && !special && sort_mode == 0 && !showing_recent() && preserve_position &&
        (previous.is_file_result() || previous.application_id) && previous_row < entries.size()) {
        const auto found =
            std::ranges::find_if(entries, [&](const auto &entry) { return same_entry(previous, entry); });
        if (found != entries.end())
            entries.move(found - entries.begin(), previous_row);
    }
    results->hint_height = entries.size() == 1 && entries.first().type == search_entry::kind::message
                               ? message_height(entries.first().title)
                               : 0;
    results->replace(std::move(entries));
    if (file_workspace)
        update_columns();
    if (file_workspace && results->rowCount())
        setFirstColumnSpanned(0, {}, results->entries.constFirst().type == search_entry::kind::message);
    // When the selected result leaves a filtered list, continue at that row or its last neighbor.
    int selected = follow_selection ? qMin(previous_row, results->rowCount() - 1) : 0;
    if (preserve_position && (!previous.path.isEmpty() || previous.application_id))
        for (qsizetype i = 0; i < results->entries.size(); ++i)
            if (same_entry(results->entries[i], previous)) {
                selected = static_cast<int>(i);
                break;
            }
    setCurrentIndex(results->index(selected, 0));
    // A model reset can clear the index without emitting currentChanged for the disabled placeholder.
    if (!currentIndex().isValid())
        sync_file_selection({});
    const auto rows = qMin(results->rowCount(), visible_rows);
    if (!compact && files_enabled) {
        setMinimumHeight(0);
        setMaximumHeight(QWIDGETSIZE_MAX);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        setVisible(true);
    } else {
        const auto row_height = appearance::scaled(service.settings, compact ? quick_row_height : 60);
        const auto preferred_height = qMax(results->hint_height, rows * row_height) + (rows ? 4 : 0);
        setProperty("preferred_height", preferred_height);
        setFixedHeight(preferred_height);
        setVisible(rows > 0);
    }
    if (preserve_position) {
        visible_view->doItemsLayout();
        visible_view->verticalScrollBar()->setValue(scroll_position);
        if (top_index.isValid())
            for (int row = 0; row < results->rowCount(); ++row)
                if (same_entry(results->entries[row], top_entry)) {
                    visible_view->scrollTo(results->index(row, 0), QAbstractItemView::PositionAtTop);
                    visible_view->verticalScrollBar()->setValue(visible_view->verticalScrollBar()->value() -
                                                                top_offset);
                    break;
                }
        if (follow_selection && currentIndex().isValid() && !selected_visible())
            visible_view->scrollTo(currentIndex());
    }
    setProperty("rendered_query", input.text());
    emit height_changed();
}

void SearchResults::update_applications() {
    const SearchQuery query(input.text());
    const bool recent = showing_recent();
    const auto cutoff = service.recent_cutoff();
    const bool blank = input.text().trimmed().isEmpty();
    QVector<QPair<int, int>> best;
    const auto better = [this, recent](const auto &left, const auto &right) {
        if (left.second != right.second)
            return left.second < right.second;
        const auto &a = service.model.at(left.first);
        const auto &b = service.model.at(right.first);
        if (a.favorite != b.favorite)
            return a.favorite;
        if (recent && a.last_launch != b.last_launch)
            return a.last_launch > b.last_launch;
        if (a.launch_count != b.launch_count)
            return a.launch_count > b.launch_count;
        if (a.last_launch != b.last_launch)
            return a.last_launch > b.last_launch;
        const auto comparison =
            QString::localeAwareCompare(service.model.search_name(left.first), service.model.search_name(right.first));
        return comparison == 0 ? service.model.at(left.first).id < service.model.at(right.first).id : comparison < 0;
    };
    // Retain every match so results beyond the visible rows remain scrollable.
    for (int row = 0; row < service.model.rowCount(); ++row) {
        const auto &record = service.model.at(row);
        if (!compact && ((service.section() == "favorites" && !record.favorite) ||
                         (service.section() == "running" && !record.running) ||
                         !std::all_of(service.tags().cbegin(), service.tags().cend(),
                                      [&](const QString &tag) { return has_tag(record.tags, tag); })))
            continue;
        if (recent && !record.available)
            continue;
        if (blank && !record.favorite && (!record.launch_count || record.last_launch <= cutoff / 1000))
            continue;
        const auto rank = query.rank(service.model.search_data(row));
        if (rank < 0)
            continue;
        best.append({row, rank});
    }
    std::sort(best.begin(), best.end(), better);
    QVector<search_entry> entries;
    for (const auto &candidate : best) {
        if (!SearchQuery::accepts_rank(candidate.second, best.front().second))
            break;
        const auto &record = service.model.at(candidate.first);
        auto title = record.name;
        if (!record.default_launch_profile.isEmpty()) {
            const auto mode = record.default_launch_profile == "private"
                                  ? QCoreApplication::translate("Fora.Deck", "Private mode")
                              : record.default_launch_profile == "normal"
                                  ? QCoreApplication::translate("Fora.Deck", "Normal mode")
                                  : QCoreApplication::translate("Fora.Deck", "Profile: %1")
                                        .arg(QFileInfo(record.default_launch_profile.mid(8)).fileName());
            title += " · " + mode;
        }
        entries.append({search_entry::kind::application, title, record.path, record.id, record.favorite,
                        candidate.second, record.launch_count, record.last_launch, 0, 0});
        entries.last().favorite = record.favorite;
    }
    application_entries = entries;
}

void SearchResults::set_search_active(const bool active) {
    if (search_active == active)
        return;
    search_active = active;
    if (!active && compact) {
        setProperty("rendered_query", {});
        configure_files();
        return;
    }
    update_query();
}

void SearchResults::update_query(const bool debounce_files) {
    if (sample_action) {
        sample_action->setVisible(files_enabled && service.files->content_available() &&
                                  service.files->analysis_scope().features.photos);
        // A query handed off from quick search or a saved rule can change without a textEdited signal.
        if (!files_enabled || !search_active || !input.text().isEmpty() ||
            (file_workspace && service.active_collection()))
            reset_sample(false);
    }
    if (action_menu)
        action_menu->close();
    pending_launch = 0;
    file_delay.stop();
    if (property("rendered_query").toString() != input.text())
        setCurrentIndex({});
    ++*generation;
    pending_path.clear();
    // Hidden quick search shares the library's single index worker. Cancel stale work until it reopens.
    if (!search_active) {
        file_matches.clear();
        rendered_file_query.reset();
        return;
    }
    if (!compact && ((file_workspace && !files_enabled) || (!file_workspace && service.file_search_active()))) {
        special = false;
        if (!file_workspace)
            replace_entries({});
        return;
    }
    const auto text = input.text().trimmed();
    if (compact && text.startsWith('@')) {
        special = true;
        rendered_file_query.reset();
        file_matches.clear();
        const SearchQuery query(text.mid(1).trimmed());
        QVector<search_entry> entries;
        for (const auto &workspace : service.catalog().workspaces) {
            const auto rank = query.rank(SearchQuery::prepare(workspace.name, {}, {}), false);
            if (rank >= 0) {
                const auto count = static_cast<int>(workspace.items.size());
                const auto applications = static_cast<int>(
                    std::ranges::count(workspace.items, workspace_item_kind::application, &workspace_item::kind));
                const auto files = static_cast<int>(
                    std::ranges::count(workspace.items, workspace_item_kind::file, &workspace_item::kind));
                QStringList details;
                if (!count || applications + files != count) {
                    details << (count == 1 ? QCoreApplication::translate("Workspaces", "Run workspace · 1 resource")
                                           : QCoreApplication::translate("Workspaces", "Run workspace · %n resources",
                                                                         nullptr, count));
                } else {
                    if (applications)
                        details << (applications == 1 ? QCoreApplication::translate("Workspaces", "1 application")
                                                      : QCoreApplication::translate("Workspaces", "%n applications",
                                                                                    nullptr, applications));
                    if (files)
                        details << (files == 1 ? QCoreApplication::translate("Workspaces", "1 file")
                                               : QCoreApplication::translate("Workspaces", "%n files", nullptr, files));
                }
                search_entry entry{search_entry::kind::workspace, workspace.name, details.join(" · ")};
                entry.rank = rank;
                entry.workspace_id = workspace.id;
                entries.append(std::move(entry));
            }
        }
        std::stable_sort(entries.begin(), entries.end(),
                         [](const auto &left, const auto &right) { return left.rank < right.rank; });
        if (entries.isEmpty() && service.catalog().workspaces.isEmpty())
            entries.append({search_entry::kind::workspace, QCoreApplication::translate("Workspaces", "New workspace"),
                            QCoreApplication::translate("Workspaces", "Choose applications, files or links")});
        else if (entries.isEmpty())
            entries.append({search_entry::kind::message,
                            QCoreApplication::translate("Workspaces", "No workspaces match your search."),
                            {}});
        replace_entries(std::move(entries));
        return;
    }
    // Only an explicit search can browse outside the index. Rules always stay within their saved scope.
    const bool in_collection = file_workspace && service.active_collection();
    special = !in_collection && files_enabled && search_query::is_path(text);
    if (special) {
        file_matches.clear();
        pending_path = search_query::expanded_path(text);
        // Keep the selected file on a refresh, but never show the previous folder for a new query.
        if (!file_workspace || rendered_file_query != current_file_query()) {
            rendered_file_query.reset();
            replace_entries({{search_entry::kind::message, QCoreApplication::translate("Fora.Deck", "…"), {}, 0}});
        }
        if (!path_busy)
            read_path();
        return;
    }
    const auto calculation = search_query::calculate(text);
    // A numeric filename mask such as "2026*" is also an incomplete calculation.
    special = !in_collection && calculation.recognized &&
              !(files_enabled && !calculation.value && search_query::file_pattern(text).has_value());
    if (special) {
        rendered_file_query.reset();
        file_matches.clear();
        if (calculation.value) {
            const auto number = QString::number(*calculation.value, 'g', 15);
            search_entry entry{search_entry::kind::calculation, "= " + number, number, 0};
            if (compact)
                entry.context = text;
            replace_entries({entry});
        } else
            replace_entries({{search_entry::kind::message, QCoreApplication::translate("Fora.Deck", "—"), {}, 0}});
    } else {
        if (!files_enabled)
            file_matches.clear();
        application_entries.clear();
        if (compact && (!files_enabled || mixed) && sample.path.isEmpty())
            update_applications();
        if (compact && files_enabled && rendered_file_query == current_file_query()) {
            // A theme or scale change must not briefly replace content results with filename suggestions.
            update_entries(false);
        } else if (file_workspace && rendered_file_query == current_file_query()) {
            if (!currentIndex().isValid())
                setCurrentIndex(results->index(0, 0));
            else
                sync_file_selection(currentIndex());
        } else {
            rendered_file_query.reset();
            if (file_workspace && !debounce_files) {
                file_matches.clear();
                replace_entries({{search_entry::kind::message, QCoreApplication::translate("Fora.Deck", "…"), {}, 0}});
            } else {
                update_entries();
            }
        }
        if (files_enabled && debounce_files)
            file_delay.start();
        else if (files_enabled)
            update_files();
    }
}

SearchResults::file_query SearchResults::current_file_query() const {
    const int limit =
        compact ? 30
                : qBound(1, service.settings.value("files/result_limit", FileManager::default_result_limit).toInt(),
                         FileManager::max_result_limit);
    // A sort change starts a new search but can keep the previous rows visible until it finishes.
    return {input.text(),
            compact ? QStringList{} : service.tags(),
            !compact && service.section() == "favorites",
            limit,
            has_sample()       ? file_search_target::photos
            : showing_recent() ? file_search_target::quick_start
            : mixed            ? file_search_target::everywhere
                               : file_target(),
            sample,
            compact ? file_collection{} : service.collection_options()};
}

void SearchResults::update_files() {
    const auto expected = generation->load();
    const auto query = current_file_query();
    const auto display = [this, query](quint64 request, QVector<file_match> matches) {
        if (request != generation->load() || !files_enabled || !search_active || current_file_query() != query)
            return;
        rendered_file_query = query;
        file_matches = std::move(matches);
        update_entries(false);
    };
    // On a refresh a names-only preview could move Enter and Copy off a selected content match.
    const file_search_callback preview = rendered_file_query == query && !file_matches.isEmpty()
                                             ? file_search_callback{}
                                             : file_search_callback{display};
    service.files->search(query.text, expected, this, display, generation, service.catalog().file_usage, query.tags,
                          query.favorites_only, query.limit, sort_mode, query.target, preview, query.sample,
                          query.collection);
}

search_entry search_results::file_entry(const file_match &match, bool compact, bool similar) {
    search_entry row{search_entry::kind::working_file,
                     match.name,
                     match.path,
                     0,
                     match.saved,
                     match.rank,
                     match.use_count,
                     match.last_used,
                     match.location,
                     match.depth};
    const auto suffix = !match.path.isEmpty()   ? QFileInfo(match.path).suffix().toCaseFolded()
                        : !match.name.isEmpty() ? QFileInfo(match.name).suffix().toCaseFolded()
                                                : match.extension;
    row.indexed_directory = match.directory;
    if (match.directory)
        row.type = search_entry::kind::directory;
    else if ((!match.path.isEmpty() || !suffix.isEmpty()) && !FileManager::supports_file_extension(suffix))
        row.type = search_entry::kind::indexed_name;
    row.tags = match.tags;
    row.favorite = match.favorite;
    row.modified = match.modified;
    row.size = match.size;
    row.extension = match.directory ? QString{} : suffix;
    row.added = match.added;
    row.available = match.available;
    row.volume_root = match.volume_root;
    row.volume_device = match.volume_device;
    row.revision = match.revision;
    if (row.reveal_only()) {
        // A stale saved link or a delayed content hit cannot grant preview actions to a metadata-only format.
        row.match_detail = QCoreApplication::translate("Fora.Deck", "Show in folder");
        return row;
    }
    row.moments = match.moments;
    // The index lists scenes in time order. Open the strongest match shown in the compact row first.
    if (match.moment_ms >= 0) {
        row.moments.removeAll(match.moment_ms);
        row.moments.prepend(match.moment_ms);
    }
    row.excerpt = match.excerpt;
    row.speech_ms = match.speech_ms;
    row.context = match.context;
    row.highlights = match.highlights;
    row.text_position = match.text_position;
    row.phrase = match.phrase;
    QStringList details;
    if (match.moment_ms >= 0) {
        QStringList times;
        for (const auto time : row.moments)
            times.append(media_time(time));
        details.append(QCoreApplication::translate("Fora.Deck", "Video · %1")
                           .arg(times.isEmpty() || compact ? media_time(match.moment_ms) : times.join(", ")));
    } else if (match.image_score > 0)
        details.append(!similar ? QCoreApplication::translate("Fora.Deck", "Image content")
                                : QCoreApplication::translate("Fora.Deck", "Similar image"));
    if (!match.excerpt.isEmpty()) {
        if (match.speech_ms >= 0)
            details.append(QCoreApplication::translate("Fora.Deck", "Speech at %1").arg(media_time(match.speech_ms)));
        else if (ContentWorker::supports_image(match.extension))
            details.append(QCoreApplication::translate("Fora.Deck", "Text in images"));
        else if (match.extension == "pdf")
            details.append(QCoreApplication::translate("Fora.Deck", "Page %1").arg(match.text_position));
        else if (match.extension == "docx" || match.extension == "odt" || match.extension == "rtf")
            details.append(QCoreApplication::translate("Fora.Deck", "Paragraph %1").arg(match.text_position));
        else
            details.append(QCoreApplication::translate("Fora.Deck", "Line %1").arg(match.text_position));
        row.location_label = details.last();
        if (match.speech_ms >= 0)
            row.location_label = media_time(match.speech_ms);
        else if (ContentWorker::supports_image(match.extension))
            row.location_label = QCoreApplication::translate("Fora.Deck", "Line %1").arg(match.text_position);
        if (const auto end = ocr_lines_end(row); end >= 0) {
            const auto before = QStringView(row.context).first(row.highlights.constFirst().first);
            const auto start = before.lastIndexOf('\n') + 1;
            const auto lines = row.context.mid(start, end - start).simplified();
            if (!lines.isEmpty() && lines.size() <= row.excerpt.size())
                row.excerpt = lines;
        }
        details.prepend(row.excerpt);
    }
    row.match_detail = details.join(QStringLiteral(" · "));
    return row;
}

void SearchResults::update_entries(const bool refine_files) {
    if (!files_enabled) {
        replace_entries(compact ? application_entries : QVector<search_entry>{});
        return;
    }
    // Refine the last completed file search while its replacement is still pending.
    const auto query = current_file_query();
    const auto matches =
        !refine_files ? file_matches
        : (query.target != file_search_target::names && query.target != file_search_target::everywhere) ||
                !sample.path.isEmpty()
            ? QVector<file_match>{}
            : FileManager::filter_matches(input.text(), file_matches, query.collection);
    QVector<search_entry> entries = mixed ? application_entries : QVector<search_entry>{};
    if (matches.isEmpty() && entries.isEmpty()) {
        if (refine_files && query.target != file_search_target::names && !input.text().trimmed().isEmpty())
            replace_entries(
                {{search_entry::kind::message, QCoreApplication::translate("Fora.Deck", "Searching…"), {}, 0}});
        else
            replace_entries({});
        return;
    }
    entries.reserve(entries.size() + matches.size());
    for (const auto &match : matches) {
        if (refine_files && !compact &&
            ((service.section() == "favorites" && !match.favorite) ||
             !std::all_of(service.tags().cbegin(), service.tags().cend(),
                          [&](const auto &tag) { return has_tag(match.tags, tag); })))
            continue;
        entries.append(search_results::file_entry(match, compact, !sample.path.isEmpty()));
    }
    if (mixed) {
        const bool start = query.target == file_search_target::quick_start;
        const int leading = start ? 1 : 2;
        if (application_entries.size() > leading && !matches.isEmpty()) {
            // Reserve immediate launches at the top without dropping the remaining application matches.
            std::rotate(entries.begin() + leading, entries.begin() + application_entries.size(), entries.end());
        }
        if (start) {
            // Don't select a recent application while a pinned file may still arrive above it.
            if (refine_files && !service.files->metadata_values().isEmpty())
                entries.removeIf([](const auto &entry) { return !entry.favorite; });
            else
                std::stable_partition(entries.begin(), entries.end(), [](const auto &entry) { return entry.favorite; });
        }
    }
    // A user can edit a preview row before the background search finishes.
    if (file_workspace && refine_files && !entries.isEmpty())
        rendered_file_query = current_file_query();
    if (!file_workspace || entries != results->entries)
        replace_entries(std::move(entries));
    else if (property("rendered_query").toString() != input.text()) {
        // A refined query can keep every row but still needs a keyboard target.
        setProperty("rendered_query", input.text());
        setCurrentIndex(results->index(0, 0));
    }
}

void SearchResults::read_path() {
    path_busy = true;
    active_generation = generation->load();
    // Only one disk request is active per field; newer input replaces the pending request.
    path_watcher.setFuture(
        QtConcurrent::run(search_results::directory_entries, pending_path, generation, active_generation,
                          service.catalog().file_usage, service.files->saved_path_keys(), true,
                          service.files->metadata_values(), compact ? QStringList{} : service.tags(),
                          !compact && service.section() == "favorites", QHash<QString, qint64>{}, sort_mode,
                          service.files->directory_date_reader(), service.files->directory_name_reader()));
    pending_path.clear();
}

bool SearchResults::open_path(const QString &path) {
    return desktop_platform::open_url(QUrl::fromLocalFile(path));
}

bool search_results::reveal_name(DesktopService &service, const search_entry &entry) {
    if (!entry.reveal_only() || entry.path.isEmpty() || service.profile_busy() || service.restart_required())
        return false;
    const bool directory = entry.type == search_entry::kind::directory;
    const QFileInfo target(entry.path);
    if (entry.available && target.isDir() == directory &&
        service.files->directory_name_reader()(target) == QStringList{entry.volume_root, entry.volume_device} &&
        (!entry.modified || target.lastModified().toMSecsSinceEpoch() == entry.modified) &&
        (directory || (target.size() == entry.size &&
                       (!entry.revision || FileManager::file_revision(entry.path) == entry.revision))) &&
        desktop_platform::reveal_file(entry.path))
        return true;
    service.notify(
        QCoreApplication::translate("Fora.Deck", "This file changed or is unavailable. Search again to check it."));
    return false;
}

void SearchResults::activate_current() {
    if (!isEnabled() || service.profile_busy() || service.restart_required())
        return;
    const auto row = currentIndex().row();
    if (row < 0 || row >= results->entries.size())
        return;
    const auto entry = results->entries[row];
    if (entry.type == search_entry::kind::open_folder) {
        if (open_path(entry.path)) {
            emit application_activated();
        } else
            service.notify(QCoreApplication::translate("Fora.Deck", "Could not open the folder."));
    } else if (entry.reveal_only()) {
        if (!search_results::reveal_name(service, entry))
            update_query();
        else
            emit application_activated();
    } else if (entry.type == search_entry::kind::directory) {
        input.setText(QDir::toNativeSeparators(entry.path + '/'));
        input.setFocus();
    } else if (entry.type == search_entry::kind::application) {
        pending_launch = service.request_launch(entry.application_id);
    } else if (entry.type == search_entry::kind::workspace) {
        if (!entry.workspace_id) {
            emit workspace_activated();
            emit service.workspace_creation_requested();
        } else if (service.workspace_runs().active() && service.workspace_runs().workspace_id() == entry.workspace_id) {
            emit workspace_activated();
        } else if (service.prepare_workspace(entry.workspace_id))
            emit workspace_activated();
    } else if (entry.is_file()) {
        if (entry.available && !search_preview::confirm_saved_drive(service, entry.path, this))
            return;
        if (!search_preview::current(service, entry)) {
            update_query();
            return;
        }
        if (open_path(entry.path)) {
            service.record_file_use(entry.path);
            emit application_activated();
        } else
            service.notify(QCoreApplication::translate("Fora.Deck", "Could not open the file."));
    } else if (entry.type == search_entry::kind::calculation)
        QApplication::clipboard()->setText(entry.path);
}

void SearchResults::show_actions() {
    const auto row = currentIndex().row();
    if (row >= 0 && row < results->entries.size() &&
        (results->entries[row].is_file() || results->entries[row].reveal_only()) && isEnabled() &&
        !service.profile_busy() && !service.restart_required()) {
        const auto entry = results->entries[row];
        if (action_menu)
            action_menu->close();
        auto *menu = new QMenu(this);
        menu->setObjectName("file_result_actions");
        action_menu = menu;
        auto *open = menu->addAction(entry.reveal_only() ? QCoreApplication::translate("Fora.Deck", "Show in folder")
                                                         : QCoreApplication::translate("Fora.Deck", "Open"));
        open->setEnabled(entry.available);
        connect(open, &QAction::triggered, this, [this, entry] {
            const auto row = currentIndex().row();
            if (row >= 0 && row < results->entries.size() && results->entries.at(row) == entry)
                activate_current();
        });
        if (entry.is_file()) {
            const auto current = [this, entry] { return search_preview::current(service, entry); };
            auto *inspect = menu->addAction(QCoreApplication::translate("SearchPreview", "Preview") + "\tF3");
            inspect->setObjectName("preview_file");
            inspect->setEnabled(entry.available);
            connect(inspect, &QAction::triggered, this, [this, entry] {
                if (selected_file_entry() == entry)
                    show_preview();
            });
            auto *copy = menu->addAction(QCoreApplication::translate("Fora.Deck", "Copy file") + '\t' +
                                         QKeySequence(QKeySequence::Copy).toString(QKeySequence::NativeText));
            copy->setObjectName("copy_file");
            copy->setEnabled(entry.available);
            connect(copy, &QAction::triggered, this, [this, entry] { search_preview::copy_file(service, entry); });
            auto *attach = menu->addAction(QCoreApplication::translate("Fora.Deck", "Add to attachments"));
            attach->setObjectName("add_attachment");
            attach->setEnabled(entry.available);
            connect(attach, &QAction::triggered, this, [this, entry] { search_preview::attach(service, entry); });
            if (entry.available && ContentWorker::supports_image(entry.extension)) {
                auto *pixels = menu->addAction(QCoreApplication::translate("Fora.Deck", "Copy image"));
                pixels->setObjectName("copy_image");
                connect(pixels, &QAction::triggered, this,
                        [this, entry] { search_preview::copy_image(service, entry, true); });
            }
            if (entry.available && service.files->content_available() &&
                ContentWorker::supports_image(entry.extension) && service.files->analysis_scope().features.photos &&
                service.files->analysis_scope().allows(entry.path)) {
                auto *similar = menu->addAction(QCoreApplication::translate("Fora.Deck", "Find similar"));
                similar->setObjectName("find_similar");
                connect(similar, &QAction::triggered, this, [this, entry, current] {
                    if (current())
                        set_file_query(query_without_sample(),
                                       {entry.path, entry.size, entry.modified, false, entry.revision});
                });
            }
            if (!entry.excerpt.isEmpty()) {
                connect(menu->addAction(QCoreApplication::translate("Fora.Deck", "Copy excerpt")), &QAction::triggered,
                        this, [this, entry] { search_preview::copy_excerpt(service, entry); });
                connect(menu->addAction(QCoreApplication::translate("Fora.Deck", "Copy with source")),
                        &QAction::triggered, this,
                        [this, entry] { search_preview::copy_excerpt(service, entry, true); });
            }
            const auto add_moment = [=, this](qint64 position) {
                const auto stamp = media_time(position);
                if (content_video::can_seek()) {
                    auto *play = menu->addAction(QCoreApplication::translate("Fora.Deck", "Play from %1").arg(stamp));
                    play->setData(position);
                    connect(play, &QAction::triggered, this,
                            [=, this] { search_preview::play_at(service, entry, position); });
                }
                connect(menu->addAction(QCoreApplication::translate("Fora.Deck", "Copy time %1").arg(stamp)),
                        &QAction::triggered, this, [=, this] { search_preview::copy_time(service, entry, position); });
            };
            for (const auto time : entry.moments)
                add_moment(time);
            if (entry.speech_ms >= 0 && !entry.moments.contains(entry.speech_ms))
                add_moment(entry.speech_ms);
            connect(menu->addAction(QCoreApplication::translate("Fora.Deck", "Show in folder")), &QAction::triggered,
                    this, [this, entry] { search_preview::reveal(service, entry); });
        }
        if (!compact && service.active_collection() > 0) {
            auto *exclude =
                menu->addAction(QCoreApplication::translate("Fora.Deck", "Exclude from this virtual folder"));
            exclude->setObjectName("exclude_collection_file");
            connect(exclude, &QAction::triggered, this, [this, entry, folder = service.active_collection()] {
                if (service.active_collection() == folder)
                    service.exclude_collection_file(entry.path);
            });
        }
        connect(menu->addAction(QCoreApplication::translate("Fora.Deck", "Copy path")), &QAction::triggered, this,
                [entry] { QApplication::clipboard()->setText(QDir::toNativeSeparators(entry.path)); });
        const bool favorite = service.files->is_favorite(entry.path);
        connect(menu->addAction(
                    QCoreApplication::translate("Fora.Deck", favorite ? "Remove from favorites" : "Add to favorites")),
                &QAction::triggered, this, [this, entry, favorite] {
                    service.files->update_metadata(entry.path, service.files->tags_for(entry.path), !favorite);
                });
        connect(menu->addAction(QCoreApplication::translate("Fora.Deck", "Edit tags")), &QAction::triggered, this,
                [this, entry] {
                    bool accepted = false;
                    const auto text = QInputDialog::getText(
                        this, QCoreApplication::translate("Fora.Deck", "Edit tags"),
                        QCoreApplication::translate("Fora.Deck", "Tags separated by commas"), QLineEdit::Normal,
                        service.files->tags_for(entry.path).join(", "), &accepted);
                    if (!accepted || service.profile_busy() || service.restart_required())
                        return;
                    QStringList tags;
                    for (auto tag : text.split(',', Qt::SkipEmptyParts)) {
                        tag = tag.trimmed();
                        if (tag.startsWith('#'))
                            tag.remove(0, 1);
                        if (!valid_tag_name(tag) || tags.size() >= catalog_limits::tags_per_application) {
                            service.notify(QCoreApplication::translate("Fora.Deck", "Invalid tag name."));
                            return;
                        }
                        if (!has_tag(tags, tag))
                            tags.append(tag);
                    }
                    service.files->update_metadata(entry.path, tags, service.files->is_favorite(entry.path));
                });
        if (entry.is_file()) {
            const bool saved = entry.saved;
            connect(menu->addAction(
                        QCoreApplication::translate("Fora.Deck", saved ? "Remove from My files" : "Save to My files")),
                    &QAction::triggered, this, [this, entry, saved] { service.files->set_saved(entry.path, !saved); });
        }
        connect(menu, &QMenu::aboutToHide, this, [this, menu] {
            if (action_menu == menu)
                action_menu = nullptr;
            menu->deleteLater();
            input.setFocus();
        });
        auto *visible_view = active_view();
        menu->popup(visible_view->viewport()->mapToGlobal(visible_view->visualRect(currentIndex()).bottomLeft()));
        menu->setActiveAction(menu->actions().first());
        return;
    }
    if (!isEnabled() || service.profile_busy() || service.restart_required() || row < 0 ||
        row >= results->entries.size() || results->entries[row].type != search_entry::kind::application)
        return;
    const auto id = results->entries[row].application_id;
    const auto *current = service.model.find(id);
    if (!current)
        return;
    const auto record = *current;
    if (action_menu)
        action_menu->close();
    auto *menu = new QMenu(this);
    action_menu = menu;
    menu->setObjectName("quick_actions");
    menu->setTitle(QCoreApplication::translate("Fora.Deck", "Application actions"));
    menu->setAccessibleName(menu->title());
    const auto launch_action = [this, menu, id](const QString &title, const Application::launch_mode mode) {
        connect(menu->addAction(title), &QAction::triggered, this,
                [this, id, mode] { pending_launch = service.request_launch_mode(id, mode); });
    };
    launch_action(QCoreApplication::translate("Fora.Deck", "Launch"), Application::launch_mode::launch);
    if (record.new_instance_error.isEmpty() && Application::file_target(record))
        launch_action(QCoreApplication::translate("Fora.Deck", "New instance"), Application::launch_mode::new_instance);
    if (record.running && !Application::process_path(record).isEmpty() &&
        desktop_platform::window_activation_supported())
        launch_action(QCoreApplication::translate("Fora.Deck", "Switch to running window"),
                      Application::launch_mode::activate_only);
    if (record.running)
        connect(menu->addAction(appearance::icon("stop"), QCoreApplication::translate("Fora.Deck", "Terminate")),
                &QAction::triggered, this, [this, id] { confirm_application_termination(service, id, window()); });
    const auto profiles = service.launch_profiles(record);
    if (!profiles.isEmpty()) {
        auto *profile_menu = menu->addMenu(QCoreApplication::translate("Fora.Deck", "Browser profile"));
        for (const auto &profile : profiles) {
            auto *action =
                profile_menu->addAction(appearance::icon(profile.kind == "private" ? "lock" : "app"), profile.name);
            action->setCheckable(true);
            action->setChecked(record.default_launch_profile == profile.id);
            connect(action, &QAction::triggered, this, [this, id, profile_id = profile.id] {
                pending_launch = service.request_launch_profile(id, profile_id);
            });
        }
    }
#ifdef Q_OS_WIN
    if (Application::target_kind(record) == "executable" &&
        QFileInfo(record.path).suffix().compare("exe", Qt::CaseInsensitive) == 0)
        launch_action(QCoreApplication::translate("Fora.Deck", "Run as administrator"),
                      Application::launch_mode::elevated);
#endif
    menu->addSeparator();
    if (Application::file_target(record) || !record.installation_directory.isEmpty())
        connect(menu->addAction(QCoreApplication::translate("Fora.Deck", "Open folder")), &QAction::triggered, this,
                [this, id] { service.open_folder(id); });
    if (Application::file_target(record) || !record.installation_directory.isEmpty())
        connect(menu->addAction(QCoreApplication::translate("Fora.Deck", "Copy path")), &QAction::triggered, this,
                [record] {
                    QApplication::clipboard()->setText(QDir::toNativeSeparators(Application::application_path(record)));
                });
    connect(menu->addAction(record.favorite ? QCoreApplication::translate("Fora.Deck", "Remove from favorites")
                                            : QCoreApplication::translate("Fora.Deck", "Add to favorites")),
            &QAction::triggered, this,
            [this, id, favorite = record.favorite] { service.update_metadata({id}, {}, {}, favorite ? 0 : 1); });
    const auto edit_action = [this, menu, id](const QString &text, const QString &focus) {
        connect(menu->addAction(text), &QAction::triggered, this,
                [this, id, focus] { edit_application(service, id, window(), focus); });
    };
    edit_action(QCoreApplication::translate("Fora.Deck", "Edit tags"), "application_tags");
    edit_action(QCoreApplication::translate("Fora.Deck", "Edit application"), "application_name");
    edit_action(QCoreApplication::translate("Fora.Deck", "Assign hotkey"), "application_hotkey");
    menu->addSeparator();
    connect(menu->addAction(QCoreApplication::translate("Fora.Deck", "Remove from library")), &QAction::triggered, this,
            [this, id, name = record.name] {
                if (QMessageBox::question(
                        window(), QCoreApplication::translate("Fora.Deck", "Remove application"),
                        QCoreApplication::translate("Fora.Deck",
                                                    "Remove “%1” from the library? The application files will be kept.")
                            .arg(name)) == QMessageBox::Yes)
                    service.remove_application(id);
            });
    connect(menu, &QMenu::aboutToHide, this, [this, menu] {
        if (action_menu == menu)
            action_menu = nullptr;
        input.setFocus();
        menu->deleteLater();
    });
    menu->popup(viewport()->mapToGlobal(visualRect(currentIndex()).bottomLeft()));
    if (!menu->actions().isEmpty())
        menu->setActiveAction(menu->actions().first());
}

bool SearchResults::eventFilter(QObject *const object, QEvent *const event) {
    if (file_workspace && event->type() == QEvent::Resize && object != this && object != &input &&
        object == active_view())
        emit layout_changed();
    if (search_active && files_enabled && (object == &input || object == active_view()) &&
        (event->type() == QEvent::KeyPress || event->type() == QEvent::ShortcutOverride)) {
        const auto *key = static_cast<QKeyEvent *>(event);
        const bool inspect = key->key() == Qt::Key_F3 && !key->modifiers();
        const bool copy = key->matches(QKeySequence::Copy) && (object != &input || !input.hasSelectedText());
        const auto entry = selected_file_entry();
        if ((inspect || copy) && !entry.path.isEmpty()) {
            if (event->type() == QEvent::KeyPress && !key->isAutoRepeat()) {
                if (inspect)
                    show_preview();
                else
                    search_preview::copy_file(service, entry);
            }
            event->accept();
            return true;
        }
    }
    const auto actions_shortcut = [](const QKeyEvent *key) {
        return key->key() == Qt::Key_F10 && key->modifiers() == Qt::ShiftModifier;
    };
    // A configured shortcut takes precedence when focus has left the search field.
    if (file_workspace && object != &input && event->type() == QEvent::KeyPress &&
        actions_shortcut(static_cast<QKeyEvent *>(event)) && object == active_view() && currentIndex().isValid()) {
        show_actions();
        event->accept();
        return true;
    }
    if (object == &input && (compact || isVisible() || (file_workspace && files_enabled)) &&
        (compact || special || (files_enabled && results->rowCount() > 0))) {
        if (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress) {
            auto *key = static_cast<QKeyEvent *>(event);
            if (compact && (key->modifiers() & ~Qt::KeypadModifier) == Qt::AltModifier && key->key() >= Qt::Key_0 &&
                key->key() <= Qt::Key_9) {
                const int row = key->key() == Qt::Key_0 ? 9 : key->key() - Qt::Key_1;
                if (row < results->rowCount() && results->entries[row].type != search_entry::kind::message) {
                    if (event->type() == QEvent::KeyPress && !key->isAutoRepeat()) {
                        setCurrentIndex(results->index(row, 0));
                        scrollTo(currentIndex());
                        activate_current();
                    }
                    event->accept();
                    return true;
                }
            }
            const bool plain = !(key->modifiers() & ~Qt::KeypadModifier);
            const bool actions_key =
                (compact || files_enabled) && ((plain && key->key() == Qt::Key_Tab) || actions_shortcut(key));
            if (actions_key && currentIndex().isValid() &&
                (results->entries[currentIndex().row()].type == search_entry::kind::application ||
                 results->entries[currentIndex().row()].is_file() ||
                 results->entries[currentIndex().row()].reveal_only())) {
                if (event->type() == QEvent::KeyPress)
                    show_actions();
                event->accept();
                return true;
            }
            if (plain && (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter || key->key() == Qt::Key_Up ||
                          key->key() == Qt::Key_Down || key->key() == Qt::Key_Escape)) {
                if (event->type() == QEvent::KeyPress) {
                    if (key->key() == Qt::Key_Escape) {
                        if (compact)
                            emit dismissed();
                        else
                            input.clear();
                    } else if (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter)
                        activate_current();
                    else {
                        const auto row = qBound(0, currentIndex().row() + (key->key() == Qt::Key_Down ? 1 : -1),
                                                qMax(0, results->rowCount() - 1));
                        setCurrentIndex(results->index(row, 0));
                        active_view()->scrollTo(currentIndex());
                    }
                }
                event->accept();
                return true;
            }
        }
    }
    return QTreeView::eventFilter(object, event);
}

int SearchResults::result_count() const {
    return static_cast<int>(std::count_if(results->entries.cbegin(), results->entries.cend(),
                                          [](const auto &entry) { return entry.type != search_entry::kind::message; }));
}

QAbstractItemView *SearchResults::active_view() {
    if (file_workspace)
        if (auto *cards = window()->findChild<QAbstractItemView *>("file_cards"); cards && cards->isVisible())
            return cards;
    return this;
}

void SearchResults::update_columns() {
    const int unit = qMax(1, fontMetrics().height());
    const int available = viewport()->width();
    const bool tags = available >= unit * 34 && std::ranges::any_of(results->entries, [](const search_entry &entry) {
                          return !entry.tags.isEmpty();
                      });
    const bool dates = available >= unit * 42 && result_count() > 0;
    setHeaderHidden(!tags && !dates);
    setColumnHidden(1, !tags);
    // The full filename already includes the extension. Keep sorting in the toolbar.
    setColumnHidden(2, true);
    setColumnHidden(3, !dates);
    setColumnHidden(4, !dates || available < unit * 58);
}

int SearchResults::message_height(const QString &text) const {
    // A translated explanation can be much longer than a result. Reserve the scrollbar gutter even when
    // it is absent so that wrapping and scrollbar visibility cannot repeatedly undo one another.
    const int available = qMax(1, maximumViewportSize().width() - verticalScrollBar()->sizeHint().width() - 32);
    const int height = search_results::layout_message(nullptr, font(), QRect(0, 0, available, 0), text);
    const int row_height = compact ? quick_row_height : file_workspace ? 52 : 60;
    return qMax(appearance::scaled(service.settings, row_height), height + 10);
}

void SearchResults::resizeEvent(QResizeEvent *const event) {
    QTreeView::resizeEvent(event);
    if (event->size().width() != event->oldSize().width() && results->hint_height && !results->entries.isEmpty()) {
        const auto height = message_height(results->entries.first().title);
        if (height != results->hint_height) {
            results->hint_height = height;
            scheduleDelayedItemsLayout();
            if (!file_workspace) {
                setProperty("preferred_height", height + 4);
                if (!compact)
                    setFixedHeight(height + 4);
                emit height_changed();
            }
        }
    }
    if (!file_workspace)
        return;
    emit layout_changed();
    const int unit = qMax(1, fontMetrics().height());
    const int available = viewport()->width();
    update_columns();
    header()->resizeSection(1, qBound(unit * 7, available / 6, unit * 12));
    header()->resizeSection(2, unit * 7);
    header()->resizeSection(3, unit * 11);
    header()->resizeSection(4, qBound(unit * 8, available / 5, unit * 15));
}

void SearchResults::set_sort_mode(const int mode) {
    sort_mode = mode;
    if (file_workspace) {
        const int column = mode == 1 ? 0 : mode == 4 ? 1 : mode == 0 || mode == 5 ? 2 : mode == 6 ? 3 : -1;
        header()->setSortIndicatorShown(column >= 0);
        header()->setSortIndicator(column, mode == 6 ? Qt::DescendingOrder : Qt::AscendingOrder);
    }
    update_query();
}

void SearchResults::toggle_favorite() {
    const auto row = currentIndex().row();
    if (!isEnabled() || service.profile_busy() || service.restart_required() || row < 0 ||
        row >= results->entries.size())
        return;
    const auto entry = results->entries[row];
    if (entry.is_file() || entry.reveal_only())
        service.files->update_metadata(entry.path, service.files->tags_for(entry.path),
                                       !service.files->is_favorite(entry.path));
}
