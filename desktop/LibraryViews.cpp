#include <QAbstractTextDocumentLayout>
#include <QActionGroup>
#include <QApplication>
#include <QButtonGroup>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHash>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLayoutItem>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QMap>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSet>
#include <QSignalBlocker>
#include <QStackedLayout>
#include <QStyle>
#include <QStyledItemDelegate>
#include <QStyleOptionButton>
#include <QStyleOptionFrame>
#include <QtConcurrent/QtConcurrentRun>
#include <QTextEdit>
#include <QtMath>
#include <QTreeView>
#include <QTreeWidget>
#include <QUrl>
#include <utility>

#include "appearance.h"
#include "Application.h"
#include "attachments.h"
#include "ContentWorker.h"
#include "DesktopService.h"
#include "editors.h"
#include "installation_manager.h"
#include "LibraryViews.h"
#include "localization.h"
#include "NotificationBanner.h"
#include "organizer_view.h"
#include "PluginPresentation.h"
#include "ProfileView.h"
#include "search_preview.h"
#include "SearchResults.h"
#include "SearchTools.h"
#include "SelectionButton.h"
#include "system_monitor.h"
#include "UiHelpers.h"
#include "usage_charts.h"
#include "WorkspacesView.h"

namespace {
using namespace ui_helpers;

void apply_plugin_region(DesktopService *service, const QString &region, QWidget *widget,
                         const QList<PluginPresentation::RegionSlot> &items = {}, QBoxLayout *box = nullptr) {
    if (auto *presentation = service->findChild<PluginPresentation *>(QString{}, Qt::FindDirectChildrenOnly))
        presentation->apply_region(region, widget, items, box);
}

class FavoriteButton final : public QPushButton {
    WidgetMotion burst{this, 190};

protected:
    void hideEvent(QHideEvent *event) override {
        pending_request = 0;
        QPushButton::hideEvent(event);
    }

    void paintEvent(QPaintEvent *event) override {
        const qreal progress = burst.currentValue().toReal();
        if (burst.state() != QAbstractAnimation::Running || progress >= 1.0) {
            QPushButton::paintEvent(event);
            return;
        }
        QStyleOptionButton option;
        initStyleOption(&option);
        option.icon = {};
        QPainter painter(this);
        style()->drawControl(QStyle::CE_PushButton, &option, &painter, this);
        painter.setRenderHint(QPainter::Antialiasing);
        const QRect area = contentsRect();
        const int limit = qMin(area.width(), area.height());
        const int size = qMin(limit, qRound(iconSize().width() * (1.0 + 0.12 * (1.0 - qAbs(2.0 * progress - 1.0)))));
        const QPointF center = QRectF(area).center();
        icon().paint(&painter, QRect(qRound(center.x() - size / 2.0), qRound(center.y() - size / 2.0), size, size));
        QColor color(PluginPresentation::widget_palette(*this).value("favorite").toString());
        if (!color.isValid())
            color = palette().color(QPalette::Link);
        color.setAlphaF(static_cast<float>(1.0 - progress));
        painter.setPen(QPen(color, 1.5, Qt::SolidLine, Qt::RoundCap));
        const qreal inner = limit * (0.26 + 0.10 * progress);
        const qreal outer = inner + limit * 0.10;
        for (const auto direction : {QPointF(-0.7, -0.7), QPointF(0.7, -0.7), QPointF(-0.7, 0.7), QPointF(0.7, 0.7)})
            painter.drawLine(center + direction * inner, center + direction * outer);
    }

public:
    quint64 pending_request = 0;
    qint64 pending_application = 0;

    FavoriteButton() {
        burst.setEasingCurve(QEasingCurve::Linear);
        connect(&burst, &QVariantAnimation::valueChanged, this, qOverload<>(&QWidget::update));
    }

    void play_burst() { burst.move(0.0, 1.0); }
    void clear_burst() { burst.move(1.0, 1.0, false); }
};

class SearchInput : public QLineEdit {
    Q_OBJECT

    QLabel *key_hint = nullptr;
    QAction *search_action = nullptr;
    bool showing_hint = false;

    void update_hint() {
        if (!key_hint)
            return;
        key_hint->setText(search_action->shortcut().toString(QKeySequence::NativeText));
        key_hint->adjustSize();
        QStyleOptionFrame frame;
        initStyleOption(&frame);
        const auto contents = style()->subElementRect(QStyle::SE_LineEditContents, &frame, this);
        const auto reserved = key_hint->width() + 12;
        const bool show = isVisible() && text().isEmpty() && !key_hint->text().isEmpty() &&
                          contents.width() > reserved + fontMetrics().horizontalAdvance(placeholderText()) +
                                                 fontMetrics().height() * 2;
        key_hint->move(contents.right() - key_hint->width() - 6, contents.center().y() - key_hint->height() / 2);
        if (show != showing_hint) {
            showing_hint = show;
            setTextMargins(0, 0, show ? reserved : 0, 0);
            key_hint->setVisible(show);
            emit hint_visibility_changed();
        } else if (show && textMargins().right() != reserved) {
            setTextMargins(0, 0, reserved, 0);
        }
    }

public:
    std::function<void(int)> move_selection;
    std::function<void()> synchronize_search;
    QList<QAction *> application_actions;

    void show_shortcut_hint(QAction *action) {
        search_action = action;
        key_hint = label({}, "key_hint");
        key_hint->setObjectName("search_shortcut_hint");
        key_hint->setWordWrap(false);
        key_hint->setAttribute(Qt::WA_TransparentForMouseEvents);
        key_hint->setParent(this);
        key_hint->hide();
        connect(action, &QAction::changed, this, [this] { update_hint(); });
        connect(this, &QLineEdit::textChanged, this, [this] { update_hint(); });
        update_hint();
    }

    bool shortcut_hint_visible() const { return showing_hint; }

signals:
    void hint_visibility_changed();

protected:
    bool event(QEvent *const event) override {
        const bool handled = QLineEdit::event(event);
        if (event->type() == QEvent::Resize || event->type() == QEvent::Show || event->type() == QEvent::Hide ||
            event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange)
            update_hint();
        if (event->type() == QEvent::PaletteChange)
            for (auto *action : actions())
                if (action->property("appearance_icon").toString() == "search")
                    action->setIcon(appearance::icon("search", palette().color(QPalette::PlaceholderText)));
        if (event->type() == QEvent::ShortcutOverride && !event->isAccepted() && synchronize_search) {
            const auto *key_event = static_cast<QKeyEvent *>(event);
            const QKeySequence sequence(key_event->keyCombination());
            const QKeySequence without_keypad(
                QKeyCombination(key_event->modifiers() & ~Qt::KeypadModifier, key_event->keyCombination().key()));
            for (auto *action : application_actions) {
                if (action->shortcuts().contains(sequence) || action->shortcuts().contains(without_keypad)) {
                    // Apply any pending request before selecting an action and checking its availability.
                    synchronize_search();
                    break;
                }
            }
        }
        return handled;
    }

    void keyPressEvent(QKeyEvent *const event) override {
        if (move_selection && (event->key() == Qt::Key_Down || event->key() == Qt::Key_Up)) {
            move_selection(event->key() == Qt::Key_Down ? 1 : -1);
            event->accept();
            return;
        }
        QLineEdit::keyPressEvent(event);
    }
};

class BackgroundFrame final : public QFrame {
    QPointer<PluginPresentation> presentation;
    const QString region;

protected:
    void paintEvent(QPaintEvent *event) override {
        QFrame::paintEvent(event);
        if (presentation)
            presentation->paint_background(*this, region);
    }

public:
    BackgroundFrame(DesktopService *service, const QString &region, QWidget *parent = nullptr)
        : QFrame(parent), presentation(service->findChild<PluginPresentation *>()), region(region) {
        if (presentation)
            connect(presentation, &PluginPresentation::background_changed, this, qOverload<>(&QWidget::update));
    }
};

template <typename View> class BackgroundView final : public View {
    QPointer<PluginPresentation> presentation;

protected:
    void paintEvent(QPaintEvent *event) override {
        if (presentation)
            presentation->paint_background(*this->viewport(), "library");
        View::paintEvent(event);
    }

    void scrollContentsBy(int dx, int dy) override {
        View::scrollContentsBy(dx, dy);
        // Qt blits the previous viewport on scroll. Keep the wallpaper anchored behind the rows.
        if (presentation && presentation->has_background("library"))
            this->viewport()->update();
    }

public:
    explicit BackgroundView(DesktopService *service) : presentation(service->findChild<PluginPresentation *>()) {
        if (presentation)
            this->connect(presentation, &PluginPresentation::background_changed, this->viewport(),
                          qOverload<>(&QWidget::update));
    }
};

class ApplicationList : public QTreeView {
    void update_columns() {
        if (!model() || model()->columnCount() < 3)
            return;
        const int unit = qMax(1, fontMetrics().height());
        const int width = viewport()->width();
        setColumnHidden(1, width < unit * 34);
        setColumnHidden(2, width < unit * 22);
        header()->resizeSection(1, qBound(unit * 7, width / 4, unit * 15));
        header()->resizeSection(2, qBound(unit * 11, width / 4, unit * 14));
    }

protected:
    void resizeEvent(QResizeEvent *const event) override {
        QTreeView::resizeEvent(event);
        update_columns();
    }
    void changeEvent(QEvent *const event) override {
        QTreeView::changeEvent(event);
        if (event->type() == QEvent::FontChange)
            update_columns();
    }

public:
    using QTreeView::QTreeView;
};

class ApplicationDelegate : public QStyledItemDelegate {
    static int scaled_size(const QStyleOptionViewItem &option, const int size) {
        return qRound(size * qMax(14, option.font.pixelSize()) / 14.0);
    }

    static void paint_tags(QPainter *painter, const QStyleOptionViewItem &option, const QRect &area,
                           const QStringList &tags, bool card = false) {
        painter->save();
        auto font = option.font;
        font.setPixelSize(scaled_size(option, 12));
        painter->setFont(font);
        const QFontMetrics metrics(font);
        const int padding = scaled_size(option, 8);
        const int gap = scaled_size(option, 5);
        const int height = qMax(scaled_size(option, 24), metrics.height() + scaled_size(option, 4));
        const int minimum = scaled_size(option, 20);
        int x = area.left();
        bool remainder = false;
        for (qsizetype index = 0; index < tags.size(); ++index) {
            const int available = area.right() - x + 1;
            if (available < minimum)
                break;
            QString text = '#' + tags[index];
            int width = metrics.horizontalAdvance(text) + padding * 2;
            const int count_width =
                index + 1 < tags.size()
                    ? metrics.horizontalAdvance('+' + QString::number(tags.size() - index - 1)) + padding * 2 + gap
                    : 0;
            if (remainder || (index > 0 && width + count_width > available)) {
                text = '+' + QString::number(tags.size() - index);
                width = qMin(available, metrics.horizontalAdvance(text) + padding * 2);
                remainder = true;
            } else if (width + count_width > available) {
                width = available - count_width;
                if (width < minimum) {
                    text = '+' + QString::number(tags.size() - index);
                    width = qMin(available, metrics.horizontalAdvance(text) + padding * 2);
                }
                remainder = true;
            }
            const QRect badge(x, area.center().y() - height / 2, width, height);
            painter->setBrush(option.palette.color(card ? QPalette::Base : QPalette::Button));
            painter->setPen(Qt::NoPen);
            painter->drawRoundedRect(badge, scaled_size(option, 6), scaled_size(option, 6));
            painter->setPen(option.palette.color(QPalette::Text));
            painter->drawText(badge.adjusted(padding, 0, -padding, 0), Qt::AlignVCenter,
                              metrics.elidedText(text, Qt::ElideRight, qMax(0, width - padding * 2)));
            x += width + gap;
            if (text.startsWith('+'))
                break;
        }
        painter->restore();
    }

    static QRect card_menu_rect(const QStyleOptionViewItem &option) {
        const int padding = scaled_size(option, 12);
        const auto body = option.rect.adjusted(4 + padding, 4 + padding, -4 - padding, -4 - padding);
        const int slot = scaled_size(option, 24);
        return QRect(body.right() - slot, body.top(), slot, slot);
    }

public:
    using QStyledItemDelegate::QStyledItemDelegate;
    QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        if (index.isValid() && index.flags() == Qt::NoItemFlags && parent()->property("file_workspace").toBool())
            return index.data(Qt::SizeHintRole).toSize();
        if (const auto *cards = qobject_cast<QListView *>(parent()); cards && cards->property("cards").toBool()) {
            const int width = scaled_size(option, 240);
            const int available = cards->viewport()->width();
            return {available > 0 ? qMin(width, available) : width, scaled_size(option, 184)};
        }
        return {100, qMax(scaled_size(option, 52), option.fontMetrics.height() + scaled_size(option, 20))};
    }
    bool editorEvent(QEvent *event, QAbstractItemModel *model, const QStyleOptionViewItem &option,
                     const QModelIndex &index) override {
        if (auto *view = qobject_cast<QListView *>(parent()); view && event->type() == QEvent::MouseButtonRelease) {
            const auto *mouse = static_cast<QMouseEvent *>(event);
            if (view->property("file_workspace").toBool() && mouse->button() == Qt::LeftButton) {
                const int padding = scaled_size(option, 12);
                const auto body = option.rect.adjusted(4 + padding, 4 + padding, -4 - padding, -4 - padding);
                const int slot = scaled_size(option, 24);
                if (QRect(body.right() - slot * 2, body.top(), slot, slot).contains(mouse->position().toPoint()))
                    return model->setData(index, !index.data(LibraryModel::favorite_role).toBool(),
                                          LibraryModel::favorite_role);
            }
            const auto menu_area = card_menu_rect(option);
            if (mouse->button() == Qt::LeftButton && menu_area.contains(mouse->position().toPoint())) {
                emit view->customContextMenuRequested(mouse->position().toPoint());
                return true;
            }
        }
        return QStyledItemDelegate::editorEvent(event, model, option, index);
    }
    void paint(QPainter *const painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        painter->setFont(option.font);
        const auto colors = option.widget ? PluginPresentation::widget_palette(*option.widget) : QJsonObject{};
        const bool plugin_themed = !colors.isEmpty();
        const bool selected = option.state & QStyle::State_Selected;
        const auto text_color =
            option.palette.color(plugin_themed && selected ? QPalette::HighlightedText : QPalette::Text);
        const QColor muted(colors.value("mutedText").toString());
        const auto secondary_color = !selected && muted.isValid() ? muted
                                     : plugin_themed              ? text_color
                                                                  : option.palette.color(QPalette::PlaceholderText);
        const QColor focus(colors.value("focus").toString());
        const auto focus_color =
            focus.isValid() ? focus : option.palette.color(plugin_themed ? QPalette::Highlight : QPalette::Link);
        auto selection_palette = option.palette;
        if (plugin_themed && selected)
            selection_palette.setColor(QPalette::Link, text_color);
        const QColor favorite_color(colors.value("favorite").toString());
        const auto star_icon = [&] {
            const bool favorite = index.data(LibraryModel::favorite_role).toBool();
            const auto filled_color = favorite_color.isValid()
                                          ? favorite_color
                                          : option.palette.color(plugin_themed ? QPalette::Highlight : QPalette::Link);
            const auto color = favorite && !(plugin_themed && selected) ? filled_color : secondary_color;
            return appearance::icon(favorite ? "favorite_filled" : "favorite", color);
        };
        if (!(index.flags() & Qt::ItemIsEnabled)) {
            painter->setPen(option.palette.color(QPalette::Disabled, QPalette::Text));
            const auto body = option.rect.adjusted(12, 0, -12, 0);
            if (parent()->property("file_workspace").toBool())
                search_results::layout_message(painter, option.font, body, index.data().toString());
            else
                painter->drawText(body, Qt::AlignVCenter,
                                  option.fontMetrics.elidedText(index.data().toString(), Qt::ElideRight, body.width()));
            painter->restore();
            return;
        }
        if (parent()->property("cards").toBool()) {
            const auto rect = option.rect.adjusted(4, 4, -4, -4);
            const int padding = scaled_size(option, 12);
            const auto body = rect.adjusted(padding, padding, -padding, -padding);
            painter->setPen(Qt::NoPen);
            painter->setBrush(option.palette.color(option.state & QStyle::State_MouseOver ? QPalette::AlternateBase
                                                                                          : QPalette::Button));
            const auto custom_radius = parent()->property("foradeckCardRadius");
            const auto radius = custom_radius.isValid() ? custom_radius.toInt() : 10;
            painter->drawRoundedRect(rect, radius, radius);
            if (option.state & QStyle::State_Selected)
                appearance::paint_selection(*painter, QRectF(rect).adjusted(.5, .5, -.5, -.5), selection_palette,
                                            radius, option.state & QStyle::State_HasFocus);
            else if (option.state & QStyle::State_HasFocus) {
                painter->setBrush(Qt::NoBrush);
                painter->setPen(QPen(focus_color, 2));
                painter->drawRoundedRect(QRectF(rect).adjusted(1, 1, -1, -1), radius, radius);
            }
            const int icon_size = scaled_size(option, 42);
            auto icon = qvariant_cast<QIcon>(index.data(Qt::DecorationRole));
            if (icon.isNull())
                icon = appearance::icon("app");
            icon.paint(painter, QRect(body.topLeft(), QSize(icon_size, icon_size)));
            const int slot = scaled_size(option, 24);
            star_icon().paint(painter, QRect(body.right() - slot * 2, body.top(), slot, slot));
            painter->setPen(text_color);
            appearance::icon("more", text_color).paint(painter, card_menu_rect(option));
            auto name_font = option.font;
            name_font.setWeight(QFont::Medium);
            painter->setFont(name_font);
            const QFontMetrics metrics(name_font);
            const int name_top = body.top() + icon_size + padding;
            if (!search_results::paint_match(*painter, index,
                                             QRect(body.left(), name_top, body.width(), metrics.height() * 2),
                                             option.palette, secondary_color)) {
                const auto name = index.data().toString();
                const auto words = name.split(' ');
                QString first_line, second_line;
                for (const auto &word : words) {
                    const auto candidate = first_line.isEmpty() ? word : first_line + ' ' + word;
                    if (second_line.isEmpty() && metrics.horizontalAdvance(candidate) <= body.width())
                        first_line = candidate;
                    else
                        second_line += (second_line.isEmpty() ? QString{} : QStringLiteral(" ")) + word;
                }
                if (first_line.isEmpty()) {
                    first_line = metrics.elidedText(name, Qt::ElideRight, body.width());
                    second_line.clear();
                }
                painter->drawText(QRect(body.left(), name_top, body.width(), metrics.height()), Qt::AlignVCenter,
                                  first_line);
                painter->drawText(QRect(body.left(), name_top + metrics.height(), body.width(), metrics.height()),
                                  Qt::AlignVCenter, metrics.elidedText(second_line, Qt::ElideRight, body.width()));
            }
            painter->setFont(option.font);
            painter->setPen(secondary_color);
            const int badge_height = scaled_size(option, 24);
            const QRect tags_rect(body.left(),
                                  body.bottom() - option.fontMetrics.height() - scaled_size(option, 8) - badge_height,
                                  body.width(), badge_height);
            paint_tags(painter, option, tags_rect, index.data(LibraryModel::tags_role).toStringList(), true);
            auto status_rect = QRect(body.left(), body.bottom() - option.fontMetrics.height(), body.width(),
                                     option.fontMetrics.height());
            if (index.data(LibraryModel::running_role).toBool()) {
                painter->setPen(Qt::NoPen);
                painter->setBrush(
                    QColor(option.palette.color(QPalette::Window).lightness() < 128 ? "#7CCDA6" : "#237A55"));
                painter->drawEllipse(QPointF(status_rect.left() + scaled_size(option, 4), status_rect.center().y()),
                                     scaled_size(option, 3), scaled_size(option, 3));
                status_rect.adjust(scaled_size(option, 16), 0, 0, 0);
            } else if (!index.data(LibraryModel::available_role).toBool()) {
                const auto size = scaled_size(option, 14);
                appearance::icon("warning").paint(
                    painter, QRect(status_rect.left(), status_rect.center().y() - size / 2, size, size));
                status_rect.adjust(scaled_size(option, 20), 0, 0, 0);
            }
            painter->setPen(secondary_color);
            const auto usage = index.data(LibraryModel::process_usage_role).toString();
            const bool folder = usage.isEmpty() && parent()->property("file_workspace").toBool();
            const auto detail = usage.isEmpty() ? index.siblingAtColumn(folder ? 4 : 2).data().toString() : usage;
            painter->drawText(
                status_rect, Qt::AlignVCenter,
                option.fontMetrics.elidedText(detail, folder ? Qt::ElideLeft : Qt::ElideRight, status_rect.width()));
            painter->restore();
            return;
        }
        const auto inset = scaled_size(option, 2);
        const auto padding = scaled_size(option, 12);
        const auto rect = option.rect.adjusted(0, inset, 0, -inset);
        const bool hover = option.state & QStyle::State_MouseOver;
        const bool focused = option.state & QStyle::State_HasFocus;
        auto row_rect = rect;
        if (const auto *view = qobject_cast<const QTreeView *>(parent())) {
            row_rect.setLeft(inset);
            row_rect.setRight(view->viewport()->width() - inset - 1);
        }
        painter->setClipRect(option.rect, Qt::IntersectClip);
        if (selected || hover || focused) {
            const auto radius = scaled_size(option, 8);
            if (selected)
                appearance::paint_selection(*painter, QRectF(row_rect).adjusted(0.5, 0.5, -0.5, -0.5),
                                            selection_palette, radius, focused);
            else {
                painter->setBrush(hover ? option.palette.alternateBase() : QBrush(Qt::NoBrush));
                painter->setPen(focused ? QPen(focus_color, 2) : QPen(Qt::NoPen));
                painter->drawRoundedRect(row_rect, radius, radius);
            }
        }
        painter->setPen(text_color);
        auto text_rect = rect.adjusted(padding, 0, -padding, 0);
        if (index.column() == 0) {
            {
                const auto star_size = scaled_size(option, 16);
                star_icon().paint(painter,
                                  QRect(text_rect.left(), rect.center().y() - star_size / 2, star_size, star_size));
                text_rect.adjust(scaled_size(option, 32), 0, 0, 0);
            }
            const int size = qMin(scaled_size(option, 32), rect.height() - padding);
            const QRect icon_rect(text_rect.left(), rect.center().y() - size / 2, size, size);
            auto icon = qvariant_cast<QIcon>(index.data(Qt::DecorationRole));
            if (icon.isNull())
                icon = appearance::icon("app", option.palette.color(QPalette::PlaceholderText));
            icon.paint(painter, icon_rect);
            text_rect.setLeft(icon_rect.right() + padding);
            auto name_font = option.font;
            name_font.setPixelSize(scaled_size(option, 14));
            name_font.setWeight(QFont::Medium);
            painter->setFont(name_font);
            if (!search_results::paint_match(*painter, index, text_rect, option.palette, secondary_color))
                painter->drawText(
                    text_rect, Qt::AlignVCenter,
                    QFontMetrics(name_font).elidedText(index.data().toString(), Qt::ElideRight, text_rect.width()));
        } else if (index.column() == 1) {
            paint_tags(painter, option, text_rect, index.data(LibraryModel::tags_role).toStringList());
        } else {
            if (parent()->property("file_workspace").toBool()) {
                const bool available = index.data(LibraryModel::available_role).toBool();
                painter->setPen(available ? option.palette.color(QPalette::Active, QPalette::PlaceholderText)
                                          : option.palette.color(QPalette::Disabled, QPalette::PlaceholderText));
                painter->drawText(
                    text_rect, Qt::AlignVCenter,
                    option.fontMetrics.elidedText(index.data().toString(), Qt::ElideMiddle, text_rect.width()));
                painter->restore();
                return;
            }
            const bool running = index.data(LibraryModel::running_role).toBool();
            const bool available = index.data(LibraryModel::available_role).toBool();
            painter->setPen(Qt::NoPen);
            const bool dark = option.palette.color(QPalette::Window).lightness() < 128;
            painter->setBrush(running     ? QColor(dark ? "#7CCDA6" : "#237A55")
                              : available ? option.palette.color(QPalette::PlaceholderText)
                                          : QColor(dark ? "#E7BD6A" : "#8A5D00"));
            const auto radius = scaled_size(option, 7) / 2.0;
            painter->drawEllipse(QPointF(text_rect.left() + scaled_size(option, 4), rect.center().y()), radius, radius);
            text_rect.adjust(scaled_size(option, 16), 0, 0, 0);
            auto small = option.font;
            small.setPixelSize(scaled_size(option, 12));
            painter->setFont(small);
            painter->setPen(secondary_color);
            painter->drawText(
                text_rect, Qt::AlignVCenter,
                QFontMetrics(small).elidedText(index.data().toString(), Qt::ElideRight, text_rect.width()));
        }
        painter->restore();
    }
};

QColor tag_color(int hue, const QColor &background) {
    return background.lightness() < 128 ? QColor::fromHsv(hue, 110, 244) : QColor::fromHsv(hue, 185, 143);
}

class TagDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;
    void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing);
        const auto rect = option.rect.adjusted(2, 2, -2, -2);
        const auto colors = option.widget ? PluginPresentation::widget_palette(*option.widget) : QJsonObject{};
        const bool selected = option.state & QStyle::State_Selected;
        const QColor themed_text(colors.value(selected ? "accentText" : "text").toString());
        if (selected) {
            auto selection_palette = option.palette;
            if (themed_text.isValid()) {
                const QColor marker(colors.value("selectionMarker").toString());
                selection_palette.setColor(QPalette::Link, marker.isValid() ? marker : themed_text);
            }
            appearance::paint_selection(*painter, QRectF(rect).adjusted(.5, .5, -.5, -.5), selection_palette, 6,
                                        option.state & QStyle::State_HasFocus);
        } else if (option.state & (QStyle::State_MouseOver | QStyle::State_HasFocus)) {
            const QColor accent(colors.value("accent").toString());
            const auto focus_color = accent.isValid() ? accent : option.palette.color(QPalette::Link);
            painter->setPen(option.state & QStyle::State_HasFocus ? QPen(focus_color, 2) : QPen(Qt::NoPen));
            painter->setBrush(option.state & QStyle::State_MouseOver ? option.palette.alternateBase()
                                                                     : QBrush(Qt::NoBrush));
            painter->drawRoundedRect(rect, 6, 6);
        }
        painter->setFont(option.font);
        const auto count = index.data(Qt::UserRole + 1).toString();
        const int count_width = option.fontMetrics.horizontalAdvance(count) + 20;
        const auto body = rect.adjusted(12, 0, -12, 0);
        painter->setPen(themed_text.isValid() ? themed_text : option.palette.color(QPalette::PlaceholderText));
        painter->drawText(body, Qt::AlignRight | Qt::AlignVCenter, count);
        const auto text_color = themed_text.isValid() ? themed_text : option.palette.color(QPalette::Text);
        const auto size = option.fontMetrics.height();
        const QColor background(colors.value("background").toString());
        const auto tint = selected
                              ? text_color
                              : tag_color(index.data(Qt::UserRole + 3).toInt(),
                                          background.isValid() ? background : qApp->palette().color(QPalette::Window));
        appearance::icon(index.data(Qt::UserRole + 2).toString(), tint)
            .paint(painter, QRect(body.left(), body.center().y() - size / 2, size, size));
        const auto text_rect = body.adjusted(size + 9, 0, -count_width, 0);
        painter->setPen(text_color);
        painter->drawText(text_rect, Qt::AlignLeft | Qt::AlignVCenter,
                          option.fontMetrics.elidedText(index.data(Qt::UserRole).toString(), Qt::ElideRight,
                                                        qMax(0, text_rect.width())));
        painter->restore();
    }
};

QWidget *navigation(const ui_context &context, QWidget *const parent) {
    auto *service = static_cast<DesktopService *>(context.service);
    auto *widget = new BackgroundFrame(service, "navigation", parent);
    widget->setProperty("panel", true);
    auto *layout = new QVBoxLayout(widget);
    layout->setContentsMargins(12, 16, 12, 12);
    layout->setSpacing(1);
    auto *brand = new QHBoxLayout;
    brand->setSpacing(10);
    auto *logo = new QLabel;
    logo->setObjectName("brand_mark");
    auto *wordmark = label({}, "brand");
    wordmark->setObjectName("brand_wordmark");
    const auto update_logo = [=] {
        const auto size = appearance::scaled(service->settings, 32);
        logo->setPixmap(qApp->windowIcon().pixmap(size, size));
        logo->setFixedSize(size, size);
        const auto *presentation = service->findChild<PluginPresentation *>();
        const auto branding = presentation ? presentation->image_theme().value("branding").toObject() : QJsonObject{};
        const auto dot = branding.value("wordmarkDotColor").toString("#F16647");
        auto text = QStringLiteral("Fora<span style=\"color:%1\">.</span>Deck").arg(dot);
        if (const auto color = branding.value("wordmarkTextColor").toString(); !color.isEmpty())
            text = QStringLiteral("<span style=\"color:%1\">%2</span>").arg(color, text);
        wordmark->setText(text);
    };
    QObject::connect(service, &DesktopService::appearance_changed, logo, update_logo);
    QObject::connect(service, &DesktopService::theme_images_changed, logo, update_logo);
    brand->addWidget(logo);
    wordmark->setTextFormat(Qt::RichText);
    wordmark->setWordWrap(false);
    wordmark->setAccessibleName("Fora.Deck");
    brand->addWidget(wordmark, 1);
    update_logo();
    layout->addLayout(brand);
    layout->addSpacing(12);
    auto *group = new QButtonGroup(widget);
    group->setExclusive(true);
    auto *presentation = service->findChild<PluginPresentation *>(QString{}, Qt::FindDirectChildrenOnly);
    const auto section_button = [=](const QString &section, const QString &title, const QString &icon) {
        auto *item = new SelectionButton(title, widget);
        item->setIcon(appearance::icon(icon));
        item->setProperty("appearance_icon", icon);
        item->setProperty("navigation_section", section);
        item->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        item->setProperty("sidebar_link", true);
        item->setMinimumHeight(appearance::scaled(service->settings, 36));
        item->setChecked(section == service->section() && service->tag().isEmpty());
        group->addButton(item);
        QObject::connect(item, &QPushButton::clicked, widget, [=] { service->navigate(section); });
        return item;
    };
    QList<PluginPresentation::RegionSlot> region_items;
    const QList<QStringList> links{
        {"overview", QCoreApplication::translate("Fora.Deck", "Overview"), "overview"},
        {"library", QCoreApplication::translate("Fora.Deck", "Library"), "library"},
        {"favorites", QCoreApplication::translate("Fora.Deck", "Favorites"), "favorite"},
        {"running", QCoreApplication::translate("Fora.Deck", "Running applications"), "running"},
        {"system_monitor", QCoreApplication::translate("SystemMonitor", "System activity"), "activity"},
        {"organizer", QCoreApplication::translate("Fora.Deck", "Organizer"), "folder"},
        {"files", QCoreApplication::translate("Fora.Deck", "My files"), "saved_file"},
        {"storage", QCoreApplication::translate("Fora.Deck", "Storage"), "database"},
        {"archive", QCoreApplication::translate("Fora.Deck", "Archives"), "lock"},
        {"scenarios", QCoreApplication::translate("Fora.Deck", "Scenarios"), "scenarios"},
        {"workspaces", QCoreApplication::translate("Workspaces", "Workspaces"), "workspaces"},
        {"plugins", QCoreApplication::translate("Fora.Deck", "Plugins"), "plugin"}};
    for (const auto &link : links) {
        if (link[0] == "running" || link[0] == "organizer" || link[0] == "storage" || link[0] == "scenarios" ||
            link[0] == "plugins")
            layout->addSpacing(7);
        auto *item = section_button(link[0], link[1], link[2]);
        if (link[0] == "library") {
            const auto update_mode = [=] {
                item->setText(service->searching_files() ? QCoreApplication::translate("Fora.Deck", "Files")
                                                         : QCoreApplication::translate("Fora.Deck", "Library"));
                item->setToolTip(item->text());
                item->setIcon(appearance::icon(service->searching_files() ? "file" : "library"));
                item->setProperty("appearance_icon", service->searching_files() ? "file" : "library");
            };
            QObject::connect(service->files, &FileManager::configuration_changed, widget, update_mode);
            QObject::connect(service, &DesktopService::navigation_changed, widget, update_mode);
            update_mode();
        }
        layout->addWidget(item);
        if (link[0] == "plugins" && presentation)
            presentation->apply_palette(item);
        if (link[0] != "plugins")
            region_items.append({link[0], layout->itemAt(layout->count() - 1)});
    }
    if (presentation) {
        // Keep plugin links outside the reorderable built-in slots and preserve focus on unchanged links.
        const auto first_page = layout->count();
        auto *plugins_button = group->buttons().last();
        const auto sync_pages = [=] {
            const auto pages = presentation->pages();
            QMap<QString, QAbstractButton *> existing;
            for (auto *item : group->buttons()) {
                if (!item->property("plugin_page").toBool())
                    continue;
                const auto section = item->property("navigation_section").toString();
                if (pages.contains(section)) {
                    existing.insert(section, item);
                } else {
                    group->removeButton(item);
                    layout->removeWidget(item);
                    item->hide();
                    item->deleteLater();
                }
            }
            int position = first_page;
            auto *previous = plugins_button;
            for (auto it = pages.begin(); it != pages.end(); ++it) {
                auto *item = existing.value(it.key());
                if (!item) {
                    item = section_button(it.key(), {}, "plugin");
                    item->setIconSize(previous->iconSize());
                    item->setProperty("plugin_page", true);
                    layout->insertWidget(position, item);
                    presentation->apply_palette(item);
                    item->show();
                }
                // Only built-in glyphs should be recolored when selection or the theme changes.
                item->setProperty("appearance_icon", it->icon.isNull() ? QVariant{"plugin"} : QVariant{});
                item->setIcon(it->icon.isNull() ? appearance::icon("plugin") : it->icon);
                auto title = it->title;
                item->setText(title.replace('&', "&&"));
                item->setAccessibleName(it->title);
                item->setToolTip(it->title.toHtmlEscaped() + " (" + it->plugin.toHtmlEscaped() + ")");
                QWidget::setTabOrder(previous, item);
                previous = item;
                ++position;
            }
        };
        QObject::connect(presentation, &PluginPresentation::pages_changed, widget, sync_pages);
        sync_pages();
    }
    layout->addSpacing(12);
    auto *tag_heading = new QHBoxLayout;
    auto *tag_title = label(QCoreApplication::translate("Fora.Deck", "My tags"), "muted");
    // A wrapping label makes the scroll area use the tag list's preferred height instead of its minimum.
    tag_title->setWordWrap(false);
    tag_heading->addWidget(tag_title, 1);
    tag_heading->addWidget(action_button(context.actions.value("add_tag"), true, ""));
    layout->addLayout(tag_heading);
    auto *tag_search = new QLineEdit;
    tag_search->setObjectName("tag_search");
    tag_search->setPlaceholderText(QCoreApplication::translate("Fora.Deck", "Search tags"));
    tag_search->setAccessibleName(tag_search->placeholderText());
    layout->addWidget(tag_search);
    auto *tags = new QListWidget;
    tags->setObjectName("tag_list");
    tags->setAccessibleName(tag_title->text());
    tags->setSelectionMode(QAbstractItemView::MultiSelection);
    tags->setItemDelegate(new TagDelegate(tags));
    tags->setMouseTracking(true);
    tags->setProperty("panel", true);
    tags->setContextMenuPolicy(Qt::CustomContextMenu);
    layout->addWidget(tags, 1);
    layout->addStretch();
    const QMap<QString, QString> symbols{{"tag", QCoreApplication::translate("Fora.Deck", "Tag")},
                                         {"folder", QCoreApplication::translate("Fora.Deck", "Folder")},
                                         {"favorite", QCoreApplication::translate("Fora.Deck", "Star")},
                                         {"play", QCoreApplication::translate("Fora.Deck", "Play")},
                                         {"web", QCoreApplication::translate("Fora.Deck", "Web")},
                                         {"keyboard", QCoreApplication::translate("Fora.Deck", "Keyboard")},
                                         {"palette", QCoreApplication::translate("Fora.Deck", "Palette")},
                                         {"lock", QCoreApplication::translate("Fora.Deck", "Lock")}};
    const QMap<int, QString> hues{{15, QCoreApplication::translate("Fora.Deck", "Coral")},
                                  {42, QCoreApplication::translate("Fora.Deck", "Amber")},
                                  {155, QCoreApplication::translate("Fora.Deck", "Mint")},
                                  {207, QCoreApplication::translate("Fora.Deck", "Blue")},
                                  {265, QCoreApplication::translate("Fora.Deck", "Violet")},
                                  {325, QCoreApplication::translate("Fora.Deck", "Pink")}};
    auto rebuild = [=] {
        const QSignalBlocker blocker(tags);
        const auto current = service->tags();
        tags->clear();
        auto tag_names = service->catalog().tags;
        QHash<QString, qsizetype> usages;
        for (const auto &tag : std::as_const(tag_names))
            usages.insert(tag_name_key(tag), 0);
        const auto count_tags = [&](const QStringList &names) {
            // Equivalent spellings in old profiles still represent one assignment per item.
            QSet<QString> counted;
            for (const auto &name : names) {
                const auto key = tag_name_key(name);
                if (counted.contains(key))
                    continue;
                counted.insert(key);
                if (!usages.contains(key))
                    tag_names.append(name);
                ++usages[key];
            }
        };
        if (service->searching_files()) {
            for (const auto &value : service->files->metadata_values())
                count_tags(value.toMap().value("tags").toStringList());
        } else {
            for (const auto &record : service->catalog().applications)
                count_tags(record.tags);
        }
        tags->setVisible(!tag_names.isEmpty());
        tag_search->setVisible(!tag_names.isEmpty());
        if (tag_names.isEmpty())
            tag_search->clear();
        tag_names.sort(Qt::CaseInsensitive);
        const auto styles = service->settings.value("appearance/tags").toMap();
        const auto choices = hues.keys();
        for (const auto &tag : tag_names) {
            const auto key = tag_name_key(tag);
            const auto usage = usages.value(key);
            auto *item = new QListWidgetItem(QString("#%1 (%2)").arg(tag, QString::number(usage)), tags);
            item->setData(Qt::UserRole, tag);
            item->setData(Qt::UserRole + 1, QString::number(usage));
            const auto style = styles.value(key).toMap();
            const auto symbol = style.value("icon").toString();
            const auto hue = style.value("hue", -1).toInt();
            item->setData(Qt::UserRole + 2, symbols.contains(symbol) ? symbol : QStringLiteral("tag"));
            // Use the canonical name, not list order or a process-specific hash seed.
            item->setData(Qt::UserRole + 3,
                          hues.contains(hue) ? hue : choices.at(qChecksum(key.toUtf8()) % choices.size()));
            item->setToolTip(item->text());
            item->setHidden(!tag.contains(tag_search->text().trimmed(), Qt::CaseInsensitive));
            item->setSizeHint({100, appearance::scaled(*context.settings, 36)});
            item->setSelected(has_tag(current, tag));
        }
    };
    QObject::connect(tag_search, &QLineEdit::textChanged, widget, [=](const QString &text) {
        for (int row = 0; row < tags->count(); ++row)
            tags->item(row)->setHidden(
                !tags->item(row)->data(Qt::UserRole).toString().contains(text.trimmed(), Qt::CaseInsensitive));
    });
    QObject::connect(service, &DesktopService::catalog_changed, widget, rebuild);
    QObject::connect(service, &DesktopService::appearance_changed, widget, rebuild);
    QObject::connect(service->files, &FileManager::metadata_changed, widget, [=] {
        if (service->searching_files())
            rebuild();
    });
    QObject::connect(service, &DesktopService::navigation_changed, widget,
                     [=, files = service->searching_files()]() mutable {
                         if (files != service->searching_files()) {
                             files = service->searching_files();
                             rebuild();
                         }
                     });
    QObject::connect(service, &DesktopService::navigation_changed, widget, [=] {
        group->setExclusive(false);
        for (auto *item : group->buttons())
            item->setChecked(service->tag().isEmpty() &&
                             item->property("navigation_section").toString() == service->section());
        group->setExclusive(true);
        const QSignalBlocker blocker(tags);
        for (int row = 0; row < tags->count(); ++row) {
            auto *item = tags->item(row);
            item->setSelected(has_tag(service->tags(), item->data(Qt::UserRole).toString()));
        }
        if (tags->currentItem() && !tags->currentItem()->isSelected())
            tags->setCurrentItem(nullptr, QItemSelectionModel::NoUpdate);
    });
    QObject::connect(tags, &QListWidget::itemClicked, widget, [=](QListWidgetItem *const item) {
        const auto tag = item->data(Qt::UserRole).toString();
        auto selected_tags = service->tags();
        if (has_tag(selected_tags, tag))
            selected_tags.removeIf([&](const QString &name) { return tag_name_key(name) == tag_name_key(tag); });
        else if (QApplication::keyboardModifiers().testFlag(Qt::ControlModifier))
            selected_tags.append(tag);
        else
            selected_tags = {tag};
        service->navigate_tags("library", selected_tags);
    });
    QObject::connect(tags, &QListWidget::itemSelectionChanged, widget, [=] {
        // Mouse clicks use the pre-click service state; keyboard selection uses the view state.
        if (QApplication::mouseButtons() != Qt::NoButton)
            return;
        QStringList selected_tags;
        for (const auto *item : tags->selectedItems())
            selected_tags.append(item->data(Qt::UserRole).toString());
        service->navigate_tags("library", selected_tags);
    });
    QObject::connect(tags, &QListWidget::customContextMenuRequested, widget, [=](const QPoint &position) {
        const auto *item = tags->itemAt(position);
        if (!item)
            return;
        const auto tag = item->data(Qt::UserRole).toString();
        const auto symbol = item->data(Qt::UserRole + 2).toString();
        const auto hue = item->data(Qt::UserRole + 3).toInt();
        QMenu menu(tags);
        auto *icons = menu.addMenu(QCoreApplication::translate("Fora.Deck", "Icon"));
        auto *colors = menu.addMenu(QCoreApplication::translate("Fora.Deck", "Color"));
        const QColor background(PluginPresentation::widget_palette(*tags).value("background").toString());
        const auto surface = background.isValid() ? background : qApp->palette().color(QPalette::Window);
        for (auto it = symbols.cbegin(); it != symbols.cend(); ++it) {
            auto *action = icons->addAction(appearance::icon(it.key(), tag_color(hue, surface)), it.value());
            action->setData(it.key());
        }
        for (auto it = hues.cbegin(); it != hues.cend(); ++it) {
            auto *action = colors->addAction(appearance::icon(symbol, tag_color(it.key(), surface)), it.value());
            action->setData(it.key());
        }
        menu.addSeparator();
        auto *edit = menu.addAction(QCoreApplication::translate("Fora.Deck", "Rename"));
        auto *remove = menu.addAction(QCoreApplication::translate("Fora.Deck", "Remove tag"));
        auto *chosen = menu.exec(tags->viewport()->mapToGlobal(position));
        if (chosen && chosen->data().isValid() && !service->profile_busy() && !service->restart_required()) {
            auto styles = service->settings.value("appearance/tags").toMap();
            const auto key = tag_name_key(tag);
            styles.insert(key,
                          QVariantMap{{"icon", icons->actions().contains(chosen) ? chosen->data().toString() : symbol},
                                      {"hue", colors->actions().contains(chosen) ? chosen->data().toInt() : hue}});
            service->settings.setValue("appearance/tags", styles);
            rebuild();
        }
        if (chosen == edit) {
            auto edit_context = context;
            edit_context.parameters.insert("tag", tag);
            open_dialog("tag_editor", edit_context);
        }
        if (chosen == remove &&
            confirm(
                widget, QCoreApplication::translate("Fora.Deck", "Remove tag"),
                QCoreApplication::translate("Fora.Deck", "Remove #") + tag +
                    QCoreApplication::translate(
                        "Fora.Deck", " from all applications and files? Saved filters will also stop using this tag.")))
            service->remove_tag(tag);
    });
    layout->addSpacing(8);
    layout->addWidget(action_button(context.actions.value("settings"), true));
    layout->addWidget(action_button(context.actions.value("tutorial"), true));
    rebuild();
    apply_plugin_region(service, "navigation", widget, region_items);
    auto *area = scroll(widget);
    QObject::connect(service, &DesktopService::navigation_changed, area, [=] {
        if (auto *current = group->checkedButton())
            area->ensureWidgetVisible(current, 0, 4);
    });
    return area;
}

// Wrapped toolbars can outgrow a short window at large text sizes. Keep the search bar fixed
// and let the page scroll to the focused control or the keyboard-selected result.
QScrollArea *scrollable_results(QWidget *page, QAbstractItemView *list, QAbstractItemView *cards = nullptr) {
    auto *area = scroll(page);
    area->setFrameShape(QFrame::NoFrame);
    area->setFocusPolicy(Qt::NoFocus);
    page->setAutoFillBackground(false);
    const auto reveal = [=](QWidget *control) {
        if (!control || !area->verticalScrollBar()->maximum() || !control->isVisible() || !page->isAncestorOf(control))
            return;
        const auto center = control->mapTo(page, control->rect().center());
        area->ensureVisible(center.x(), center.y(), 0, qMin(control->height() / 2 + 4, area->viewport()->height() / 2));
    };
    QObject::connect(qApp, &QApplication::focusChanged, area, [=](QWidget *, QWidget *now) { reveal(now); });
    QObject::connect(list->selectionModel(), &QItemSelectionModel::currentChanged, area, [=](const QModelIndex &index) {
        if (index.isValid())
            reveal(cards && cards->isVisible() ? cards : list);
    });
    return area;
}

class SavedPathDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

protected:
    void initStyleOption(QStyleOptionViewItem *option, const QModelIndex &index) const override {
        QStyledItemDelegate::initStyleOption(option, index);
        if (!option->rect.isValid() || option->fontMetrics.horizontalAdvance(option->text) <= option->rect.width())
            return;
        // The name is already in the first column. Keep its parent folder visible instead of a common path prefix.
        const auto separator = option->text.lastIndexOf(QDir::separator());
        if (separator >= 0)
            option->text.truncate(separator + 1);
        option->textElideMode = Qt::ElideLeft;
    }
};

QWidget *my_files(const ui_context &context, QWidget *const parent) {
    auto *service = static_cast<DesktopService *>(context.service);
    auto *widget = new QWidget(parent);
    auto *layout = new QVBoxLayout(widget);
    auto *heading = new AdaptiveToolbar;
    heading->addWidget(label(QCoreApplication::translate("Fora.Deck", "My files"), "heading"), 1);
    auto *add = action_button(context.actions.value("add_items"));
    heading->addWidget(add);
    const auto show_add = [=] {
        auto *toolbar_add = context.window->findChild<QWidget *>("contextual_add");
        add->setVisible(!toolbar_add || !toolbar_add->isVisibleTo(context.window));
    };
    QObject::connect(service, &DesktopService::navigation_changed, widget, show_add, Qt::QueuedConnection);
    QTimer::singleShot(0, widget, show_add);
    layout->addLayout(heading);
    layout->addWidget(label(
        QCoreApplication::translate(
            "Fora.Deck", "Use Add or save a file from the search result menu. Removing a saved file keeps it on disk."),
        "muted"));
    auto *list = new QTreeWidget;
    list->setObjectName("my_files_list");
    list->setItemDelegateForColumn(1, new SavedPathDelegate(list));
    list->setUniformRowHeights(true);
    list->setAccessibleName(QCoreApplication::translate("Fora.Deck", "My files"));
    list->setRootIsDecorated(false);
    list->setHeaderLabels(
        {QCoreApplication::translate("Fora.Deck", "Name"), QCoreApplication::translate("Fora.Deck", "Path")});
    list->header()->setSectionResizeMode(QHeaderView::Stretch);
    // Ctrl-click can clear selection without moving the keyboard focus.
    const auto selected_file = [list] {
        const auto *item = list->selectedItems().value(0);
        return item ? item->data(0, Qt::UserRole).toString() : QString{};
    };
    QObject::connect(list, &QTreeWidget::itemSelectionChanged, widget, [=] {
        if (service->section() == "files")
            service->select_file(selected_file());
    });
    layout->addWidget(list, 1);
    auto sequence = std::make_shared<quint64>(0);
    const auto reload = [=] {
        const auto request = ++*sequence;
        const auto display = [=](const QVector<file_match> &entries) {
            if (request != *sequence || service->section() != "files")
                return;
            const auto selected_path = selected_file();
            const auto update_status = [list](QTreeWidgetItem *item, const file_match &entry) {
                item->setData(0, LibraryModel::available_role, entry.available);
                if (entry.available) {
                    item->setText(0, entry.name);
                    item->setForeground(0, QBrush{});
                } else {
                    item->setText(0, entry.name + " · " + QCoreApplication::translate("Fora.Deck", "Unavailable"));
                    item->setForeground(0, list->palette().color(QPalette::PlaceholderText));
                }
            };
            bool same_paths = list->topLevelItemCount() == entries.size();
            for (int i = 0; same_paths && i < list->topLevelItemCount(); ++i)
                same_paths = list->topLevelItem(i)->data(0, Qt::UserRole).toString() == entries[i].path;
            if (same_paths) {
                // A background refresh must not reset selection or scroll when just availability changes.
                for (int i = 0; i < list->topLevelItemCount(); ++i) {
                    auto *item = list->topLevelItem(i);
                    if (item->data(0, LibraryModel::available_role).toBool() != entries[i].available)
                        update_status(item, entries[i]);
                }
                if (!selected_path.isEmpty())
                    service->select_file(selected_path);
                return;
            }
            list->clear();
            QList<QTreeWidgetItem *> items;
            items.reserve(entries.size());
            QTreeWidgetItem *selected = nullptr;
            for (const auto &entry : entries) {
                auto *item = new QTreeWidgetItem(QStringList{QString{}, QDir::toNativeSeparators(entry.path)});
                item->setData(0, Qt::UserRole, entry.path);
                update_status(item, entry);
                item->setToolTip(0, entry.path);
                item->setToolTip(1, item->text(1));
                if (entry.path == selected_path)
                    selected = item;
                items.append(item);
            }
            list->addTopLevelItems(items);
            if (selected)
                list->setCurrentItem(selected);
        };
        service->files->saved_files(widget, display, service->catalog().file_usage);
    };
    const auto refresh_visible = [=] {
        if (service->section() == "files")
            reload();
    };
    QObject::connect(service->files, &FileManager::saved_paths_changed, widget, refresh_visible);
    QObject::connect(service->files, &FileManager::index_refreshed, widget, refresh_visible);
    QObject::connect(service, &DesktopService::catalog_changed, widget, refresh_visible);
    QObject::connect(service, &DesktopService::navigation_changed, widget, refresh_visible);
    auto *tools = new AdaptiveToolbar;
    const auto action = [=](const QString &title, const std::function<void(QString)> &callback) {
        auto *control = button(title);
        tools->addWidget(control);
        const auto update_enabled = [=] {
            control->setEnabled(list->selectionModel()->hasSelection() && !service->profile_busy() &&
                                !service->restart_required());
        };
        QObject::connect(list, &QTreeWidget::itemSelectionChanged, control, update_enabled);
        QObject::connect(service, &DesktopService::profile_state_changed, control, update_enabled);
        update_enabled();
        QObject::connect(control, &QPushButton::clicked, widget, [=] {
            const auto path = selected_file();
            if (!service->profile_busy() && !service->restart_required() && !path.isEmpty())
                callback(path);
        });
    };
    const auto open = [=](const QString &path) {
        if (!FileManager::accepts_file(path) || !desktop_platform::open_url(QUrl::fromLocalFile(path)))
            service->notify(QCoreApplication::translate("Fora.Deck", "Could not open the file."));
        else
            service->record_file_use(path);
    };
    action(QCoreApplication::translate("Fora.Deck", "Open"), open);
    action(QCoreApplication::translate("Fora.Deck", "Open folder"), [](const QString &path) {
        desktop_platform::open_url(QUrl::fromLocalFile(QFileInfo(path).absolutePath()));
    });
    action(QCoreApplication::translate("Fora.Deck", "Copy path"),
           [](const QString &path) { QApplication::clipboard()->setText(QDir::toNativeSeparators(path)); });
    tools->addWidget(action_button(context.actions.value("details")));
    action(QCoreApplication::translate("Fora.Deck", "Remove from My files"),
           [=](const QString &path) { service->files->set_saved(path, false); });
    QObject::connect(list, &QTreeWidget::itemActivated, widget, [=](QTreeWidgetItem *item, int) {
        if (!service->profile_busy() && !service->restart_required())
            open(item->data(0, Qt::UserRole).toString());
    });
    layout->addLayout(tools);
    if (service->section() == "files")
        reload();
    apply_plugin_region(service, "my_files", widget,
                        {{"toolbar", heading}, {"entries", layout->itemAt(layout->indexOf(list))}});
    return scrollable_results(widget, list);
}

QWidget *search_bar(const ui_context &context, QWidget *const parent) {
    auto *service = static_cast<DesktopService *>(context.service);
    auto *widget = new QWidget(parent);
    auto *root = new QVBoxLayout(widget);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(4);
    auto *layout = new AdaptiveToolbar;
    root->addLayout(layout);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(12);
    auto *search = new SearchInput;
    search->setMaxLength(static_cast<int>(catalog_limits::text_length));
    search->setObjectName("search_input");
    search->setAccessibleName(
        QCoreApplication::translate("Fora.Deck", "Search applications and files, calculate or enter a path"));
    search->setPlaceholderText(QCoreApplication::translate("Fora.Deck", "Search, calculate or enter a path"));
    search->setClearButtonEnabled(true);
    search->show_shortcut_hint(context.actions.value("focus_search"));
    auto *search_icon = search->addAction(appearance::icon("search"), QLineEdit::LeadingPosition);
    search_icon->setProperty("appearance_icon", "search");
    auto *timer = new QTimer(widget);
    timer->setInterval(35);
    timer->setSingleShot(true);
    QObject::connect(search, &QLineEdit::textChanged, timer, qOverload<>(&QTimer::start));
    QObject::connect(&service->filter, &LibraryFilter::query_changed, search, [=](const QString &text) {
        if (search->text() != text) {
            search->setText(text);
            timer->stop();
        }
    });
    QObject::connect(timer, &QTimer::timeout, widget, [=] { service->filter.set_query(search->text()); });
    const auto reveal_search = [service] {
        const auto section = service->section();
        if (section != "library" && section != "favorites" && section != "running")
            service->navigate("library");
    };
    QObject::connect(search, &QLineEdit::textEdited, search, [=](const QString &text) {
        if (!text.isEmpty())
            reveal_search();
    });
    QObject::connect(context.actions.value("focus_search"), &QAction::triggered, search, [=] {
        if (service->section() == "system_monitor") {
            if (auto *filter = SystemMonitor::for_service(*service).visible_filter()) {
                filter->setFocus();
                filter->selectAll();
            }
            return;
        }
        reveal_search();
        search->setFocus();
        search->selectAll();
    });
    search->synchronize_search = [=] {
        timer->stop();
        if (service->section() == "scenarios")
            service->navigate("library");
        service->filter.set_query(search->text());
    };
    for (const auto &id : {"launch", "new_instance", "open_folder", "copy_path", "remove_application"})
        search->application_actions.append(context.actions.value(id));
    search->move_selection = [=](const int offset) {
        search->synchronize_search();
        auto *tree = context.window->findChild<QTreeView *>("application_list");
        auto *cards = context.window->findChild<QListView *>("application_cards");
        auto *view = cards && cards->isVisible() ? static_cast<QAbstractItemView *>(cards) : tree;
        if (view) {
            const auto count = service->filter.rowCount();
            if (!count)
                return;
            const auto row = qBound(0, view->currentIndex().row() + offset, count - 1);
            const auto index = service->filter.index(row, 0);
            view->setCurrentIndex(index);
            view->scrollTo(index);
        }
    };
    layout->addWidget(search, 1);
    auto *add = action_button(context.actions.value("add_items"));
    add->setObjectName("contextual_add");
    layout->addWidget(add);
    layout->addWidget(file_search_switch(*service, widget));
    auto *results = new SearchResults(*service, *search, false, widget);
    root->addWidget(results);
    auto *tools = search_tools(*service, *search, widget);
    root->addWidget(tools);
    const auto update_mode = [=] {
        const auto active = service->file_search_active();
        results->setVisible(!active && results->model()->rowCount() > 0);
        search->setToolTip(
            active && service->file_target() != file_search_target::names
                ? QCoreApplication::translate("Fora.Deck", "Describe a scene or enter words from a document")
            : active ? QCoreApplication::translate("Fora.Deck", "Search indexed files by filename")
                     : QCoreApplication::translate("Fora.Deck",
                                                   "#tag includes a tag; -#tag excludes it. All conditions apply."));
    };
    QObject::connect(service->files, &FileManager::configuration_changed, widget, update_mode);
    QObject::connect(service, &DesktopService::file_target_changed, widget, update_mode);
    QObject::connect(service, &DesktopService::navigation_changed, widget, update_mode);
    update_mode();
    apply_plugin_region(service, "search_bar", widget,
                        {{"toolbar", layout},
                         {"results", root->itemAt(root->indexOf(results))},
                         {"tools", root->itemAt(root->indexOf(tools))}});
    return widget;
}

void show_scan_report(const ui_context &context, QWidget *parent) {
    auto *service = static_cast<DesktopService *>(context.service);
    QDialog dialog(parent);
    dialog.setWindowTitle(QCoreApplication::translate("Fora.Deck", "Scan details"));
    prepare_dialog(&dialog, context, QSize(760, 480));
    auto *dialog_layout = new QVBoxLayout(&dialog);
    auto *text = new QPlainTextEdit(service->discovery_report());
    text->setReadOnly(true);
    text->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Scan report"));
    dialog_layout->addWidget(text);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    buttons->button(QDialogButtonBox::Close)->setText(QCoreApplication::translate("Fora.Deck", "Close"));
    auto *copy = buttons->addButton(QCoreApplication::translate("Fora.Deck", "Copy all"), QDialogButtonBox::ActionRole);
    QObject::connect(copy, &QPushButton::clicked, &dialog,
                     [text] { QApplication::clipboard()->setText(text->toPlainText()); });
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    dialog_layout->addWidget(buttons);
    dialog.exec();
}

QWidget *discovery_status(const ui_context &context, QWidget *const parent) {
    auto *service = static_cast<DesktopService *>(context.service);
    auto *container = new QWidget(parent);
    auto *container_layout = new QVBoxLayout(container);
    container_layout->setContentsMargins(0, 0, 0, 0);
    container_layout->setSpacing(0);
    auto *panel = new QFrame(container);
    auto *panel_reveal = new AnimatedReveal(panel);
    container_layout->addWidget(panel_reveal);
    auto *details_notice = new NotificationBanner(*context.settings, 0, 7000);
    container_layout->addWidget(details_notice);
    QObject::connect(service, &DesktopService::appearance_changed, details_notice,
                     &NotificationBanner::refresh_appearance);
    const auto update_details = [=] {
        if (service->is_startup_scan()) {
            details_notice->dismiss();
            return;
        }
        if (service->is_discovering())
            return;
        if (service->discovery_report().isEmpty()) {
            details_notice->dismiss();
            return;
        }
        panel_reveal->set_expanded(false);
        QString description;
        const auto &progress = service->discovery_status();
        if (progress.percent >= 90)
            description = QCoreApplication::translate("Fora.Deck", "Candidates processed: %1 of %2")
                              .arg(progress.processed)
                              .arg(progress.total);
        details_notice->show_message(QCoreApplication::translate("Fora.Deck", "Scan result"), description,
                                     QCoreApplication::translate("Fora.Deck", "Last scan details…"));
    };
    QObject::connect(service, &DesktopService::discovery_report_changed, container, update_details);
    update_details();
    details_notice->activated = [=] { show_scan_report(context, container); };
    panel->setObjectName("discovery_panel");
    auto *layout = new QVBoxLayout(panel);
    layout->setContentsMargins(16, 12, 16, 12);
    layout->setSpacing(8);
    auto *header = new QHBoxLayout;
    auto *stage = label("");
    header->addWidget(stage, 1);
    auto *percentage = label("");
    percentage->setObjectName("discovery_percentage");
    percentage->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    header->addWidget(percentage);
    auto *cancel = button(QCoreApplication::translate("Fora.Deck", "Cancel"), "quiet");
    cancel->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Cancel application scan"));
    QObject::connect(cancel, &QPushButton::clicked, service, &DesktopService::cancel_discovery);
    header->addWidget(cancel);
    layout->addLayout(header);
    auto *bar = new QProgressBar;
    bar->setObjectName("discovery_bar");
    bar->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Application scan progress"));
    bar->setTextVisible(false);
    bar->setFixedHeight(8);
    layout->addWidget(bar);
    auto *counter = label("", "caption");
    layout->addWidget(counter);
    const auto update = [=] {
        const auto &progress = service->discovery_status();
        const bool active = service->is_discovering() && !service->is_startup_scan();
        if (!active) {
            panel_reveal->set_expanded(false);
            return;
        }
        stage->setText(progress.stage);
        const bool indeterminate = progress.percent < 0;
        bar->setRange(0, indeterminate ? 0 : 100);
        if (!indeterminate)
            bar->setValue(progress.percent);
        percentage->setText(indeterminate ? "…" : QString::number(progress.percent) + '%');
        counter->setText(indeterminate
                             ? QCoreApplication::translate("Fora.Deck", "Collecting entries from the selected sources")
                             : QString(progress.percent < 90
                                           ? QCoreApplication::translate("Fora.Deck", "Entries checked: %1 of %2")
                                           : QCoreApplication::translate("Fora.Deck", "Candidates processed: %1 of %2"))
                                   .arg(progress.processed)
                                   .arg(progress.total));
        cancel->setVisible(active);
        cancel->setEnabled(service->can_cancel_discovery());
        cancel->setText(service->is_cancelling_discovery() ? QCoreApplication::translate("Fora.Deck", "Cancelling…")
                                                           : QCoreApplication::translate("Fora.Deck", "Cancel"));
        panel_reveal->set_expanded(true);
    };
    QObject::connect(service, &DesktopService::discovery_changed, panel, [=] {
        if (service->is_discovering())
            details_notice->dismiss();
        else
            update_details();
        update();
    });
    QObject::connect(service, &DesktopService::discovery_progress_changed, panel, update);
    update();
    return container;
}

QWidget *file_workspace(const ui_context &context, QWidget *const parent) {
    auto *service = static_cast<DesktopService *>(context.service);
    auto *widget = new QWidget(parent);
    auto *root = new QVBoxLayout(widget);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(12);
    auto *header = new AdaptiveToolbar;
    auto *heading = label(QCoreApplication::translate("Fora.Deck", "Files"), "heading");
    header->addWidget(heading);
    auto *count = label({}, "muted");
    header->addWidget(count, 1);
    auto *sort = search_choice();
    sort->addItems(
        {QCoreApplication::translate("Fora.Deck", "Recommended"), QCoreApplication::translate("Fora.Deck", "By name"),
         QCoreApplication::translate("Fora.Deck", "Recently opened"),
         QCoreApplication::translate("Fora.Deck", "Favorites first"),
         QCoreApplication::translate("Fora.Deck", "By tags"), QCoreApplication::translate("Fora.Deck", "By extension"),
         QCoreApplication::translate("Fora.Deck", "By date added")});
    sort->setAccessibleName(QCoreApplication::translate("Fora.Deck", "File sort order"));
    sort->setCurrentIndex(qBound(0, service->settings.value("files/sort", 0).toInt(), 6));
    const auto refresh_sort_icons = [sort] {
        const auto icon = appearance::icon("sort");
        for (int index = 0; index < sort->count(); ++index)
            sort->setItemIcon(index, icon);
    };
    QObject::connect(service, &DesktopService::appearance_changed, sort, refresh_sort_icons, Qt::QueuedConnection);
    QObject::connect(service, &DesktopService::theme_images_changed, sort, refresh_sort_icons);
    refresh_sort_icons();
    header->addWidget(sort);
    auto *presentation = search_choice();
    presentation->setObjectName("file_view_mode");
    presentation->addItems(
        {QCoreApplication::translate("Fora.Deck", "List"), QCoreApplication::translate("Fora.Deck", "Cards")});
    presentation->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Library view"));
    presentation->setCurrentIndex(qBound(0, service->settings.value("files/view", 0).toInt(), 1));
    header->addWidget(presentation);
    auto *actions = button({}, "quiet", "more");
    actions->setObjectName("file_actions");
    actions->setProperty("icon_only", true);
    actions->setAccessibleName(QCoreApplication::translate("Fora.Deck", "File actions"));
    actions->setToolTip(actions->accessibleName());
    header->addWidget(actions);
    auto *refresh = button({}, "quiet", "refresh");
    refresh->setProperty("icon_only", true);
    refresh->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Refresh index"));
    refresh->setToolTip(refresh->accessibleName());
    QObject::connect(refresh, &QPushButton::clicked, service->files, &FileManager::rescan);
    header->addWidget(refresh);
    auto *save_search = button(QCoreApplication::translate("Fora.Deck", "Save search"), "quiet", "folder");
    save_search->setObjectName("save_search");
    header->addWidget(save_search);
    root->addLayout(header);
    auto *active_folder = new QWidget;
    auto *folder_row = new QHBoxLayout(active_folder);
    folder_row->setContentsMargins(0, 0, 0, 0);
    auto *folder_title = label({}, "subheading");
    folder_title->setObjectName("active_collection");
    folder_row->addWidget(folder_title, 1);
    auto *leave = button(QCoreApplication::translate("Fora.Deck", "Close folder"), "quiet", "x");
    leave->setObjectName("leave_collection");
    folder_row->addWidget(leave);
    active_folder->hide();
    root->addWidget(active_folder);
    QObject::connect(leave, &QPushButton::clicked, service, &DesktopService::clear_filters);
    QObject::connect(service, &DesktopService::collection_changed, widget, [=] {
        const auto &folders = service->catalog().filters;
        const auto found = std::ranges::find(folders, service->active_collection(), &saved_filter::id);
        active_folder->setVisible(found != folders.cend());
        if (found != folders.cend() && found->collection) {
            folder_title->setText(found->name);
            sort->setCurrentIndex(found->collection->sort_mode);
        }
    });
    auto *input = context.window->findChild<QLineEdit *>("search_input");
    if (!input) {
        // Plugin search bars can publish queries through the shared filter without exposing a QLineEdit.
        input = new QLineEdit(widget);
        input->hide();
        input->setText(service->filter.text());
        QObject::connect(&service->filter, &LibraryFilter::query_changed, input, &QLineEdit::setText);
    }
    QObject::connect(save_search, &QPushButton::clicked, widget, [=] {
        if (input->text() != service->filter.text())
            service->filter.set_query(input->text());
        save_current_search(*service, widget);
    });
    auto *view = new SearchResults(*service, *input, false, widget, true);
    view->setObjectName("file_list");
    view->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Files"));
    view->setProperty("file_workspace", true);
    view->setItemDelegate(new ApplicationDelegate(view));
    view->set_sort_mode(sort->currentIndex());
    QObject::connect(view, &SearchResults::sort_requested, sort, &QComboBox::setCurrentIndex);
    auto *cards = new QListView;
    cards->setObjectName("file_cards");
    cards->setAccessibleName(view->accessibleName());
    cards->setProperty("cards", true);
    cards->setProperty("file_workspace", true);
    cards->setModel(view->model());
    cards->setUniformItemSizes(true);
    cards->setSelectionModel(view->selectionModel());
    view->installEventFilter(view);
    cards->installEventFilter(view);
    cards->setItemDelegate(new ApplicationDelegate(cards));
    cards->setViewMode(QListView::IconMode);
    cards->setResizeMode(QListView::Adjust);
    cards->setMovement(QListView::Static);
    cards->setSelectionMode(QAbstractItemView::SingleSelection);
    cards->setDragDropMode(QAbstractItemView::DragOnly);
    cards->setDefaultDropAction(Qt::CopyAction);
    cards->setEditTriggers(QAbstractItemView::NoEditTriggers);
    cards->setMouseTracking(true);
    cards->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *stack = new QStackedLayout;
    stack->setContentsMargins(0, 0, 0, 0);
    stack->addWidget(view);
    stack->addWidget(cards);
    root->addLayout(stack, 1);
    auto *area = scrollable_results(widget, view, cards);
    // A wrapped toolbar can make the vertical scrollbar appear. Derive the
    // breakpoints from the outer area so that the scrollbar cannot undo them.
    const auto toolbar_width = [area] {
        return area->maximumViewportSize().width() - area->verticalScrollBar()->sizeHint().width();
    };
    const auto update_count = [=] {
        const auto value = QString::number(view->result_count());
        const int minimum = heading->sizeHint().width() + count->fontMetrics().horizontalAdvance(value) +
                            sort->sizeHint().width() + presentation->sizeHint().width() + 3 * header->spacing();
        const bool full = toolbar_width() >= minimum;
        heading->setVisible(full);
        count->setText(full ? value : heading->text() + " · " + value);
    };
    QObject::connect(view, &SearchResults::layout_changed, widget, update_count);
    QObject::connect(sort, &QComboBox::currentIndexChanged, widget, update_count);
    const auto update_view = [=] {
        // Messages and path navigation retain the readable list presentation.
        stack->setCurrentIndex(presentation->currentIndex() && view->result_count() && !view->handles_query() ? 1 : 0);
        update_count();
    };
    QObject::connect(view, &SearchResults::height_changed, widget, update_view);
    QObject::connect(presentation, &QComboBox::currentIndexChanged, widget, [=](const int mode) {
        if (!service->profile_busy() && !service->restart_required())
            service->settings.setValue("files/view", mode);
        update_view();
    });
    QObject::connect(sort, &QComboBox::currentIndexChanged, widget, [=](const int mode) {
        if (!service->profile_busy() && !service->restart_required())
            service->settings.setValue("files/sort", mode);
        view->set_sort_mode(mode);
    });
    QObject::connect(cards, &QListView::activated, view, &SearchResults::activate_current);
    cards->setContextMenuPolicy(Qt::CustomContextMenu);
    QObject::connect(cards, &QWidget::customContextMenuRequested, widget, [=](const QPoint &position) {
        const auto index = cards->indexAt(position);
        if (index.isValid()) {
            view->setCurrentIndex(index);
            view->show_actions();
        }
    });
    root->addWidget(view->action_bar(widget));
    auto *footer = new AdaptiveToolbar;
    auto *hint =
        label(QCoreApplication::translate("Fora.Deck", "↑↓  Select     Enter  Open     Shift+F10  Actions"), "caption");
    footer->addWidget(hint, 1);
    auto *attachments = button({}, "quiet", "copy");
    attachments->setObjectName("open_attachments");
    const auto refresh_set = [=] {
        attachments->setText(
            QCoreApplication::translate("Fora.Deck", "Attachments · %1").arg(service->attachments->size()));
    };
    QObject::connect(service->attachments, &AttachmentSet::changed, attachments, refresh_set);
    QObject::connect(attachments, &QPushButton::clicked, widget, [=] { service->attachments->show(widget); });
    refresh_set();
    footer->addWidget(attachments);
    auto *open = button(QCoreApplication::translate("Fora.Deck", "Open"), "quiet", "file");
    footer->addWidget(open);
    QObject::connect(open, &QPushButton::clicked, view, &SearchResults::activate_current);
    auto *details = action_button(context.actions.value("details"), true, QStringLiteral(""));
    footer->addWidget(details);
    QObject::connect(actions, &QPushButton::clicked, view, &SearchResults::show_actions);
    root->addLayout(footer);
    auto *status = label(service->files->status(), "caption");
    root->addWidget(status);
    QObject::connect(service->files, &FileManager::status_changed, status,
                     [=] { status->setText(service->files->status()); });
    const auto fit_controls = [=] {
        const int width = toolbar_width();
        const int unit = qMax(1, widget->fontMetrics().height());
        hint->setVisible(width > unit * 41);
        const auto *panel = widget->window()->findChild<QWidget *>("details");
        const bool inspector = panel && panel->isVisible();
        details->setVisible(!inspector);
        open->setVisible(!inspector);
        const bool narrow = width < unit * 31;
        save_search->setText(narrow ? QString{} : QCoreApplication::translate("Fora.Deck", "Save search"));
        save_search->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Save search"));
    };
    QObject::connect(view, &SearchResults::layout_changed, widget, fit_controls);
    fit_controls();
    const auto update_enabled = [=] {
        const bool enabled = !service->profile_busy() && !service->restart_required();
        cards->setEnabled(enabled);
        refresh->setEnabled(enabled);
        save_search->setEnabled(enabled && !view->has_sample());
        const auto tip =
            view->has_sample()
                ? QCoreApplication::translate("Fora.Deck", "Remove the sample image to save a smart folder.")
                : QCoreApplication::translate("Fora.Deck", "Save this search as a smart folder");
        save_search->setToolTip(tip);
        save_search->setAccessibleDescription(tip);
        open->setEnabled(enabled && view->currentIndex().flags().testFlag(Qt::ItemIsEnabled));
        actions->setEnabled(open->isEnabled());
    };
    QObject::connect(service, &DesktopService::profile_state_changed, widget, update_enabled);
    QObject::connect(view, &SearchResults::sample_changed, widget, update_enabled);
    QObject::connect(view->selectionModel(), &QItemSelectionModel::currentChanged, widget, update_enabled);
    QObject::connect(view, &SearchResults::height_changed, widget, update_enabled);
    update_view();
    update_enabled();
    apply_plugin_region(
        service, "file_workspace", widget,
        {{"toolbar", header}, {"results", stack}, {"footer", footer}, {"status", root->itemAt(root->indexOf(status))}});
    return area;
}

QWidget *library(const ui_context &context, QWidget *const parent) {
    auto *service = static_cast<DesktopService *>(context.service);
    auto *widget = new QWidget(parent);
    auto *root = new QVBoxLayout(widget);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(12);
    auto *header = new AdaptiveToolbar;
    auto *title = label(QCoreApplication::translate("Fora.Deck", "Library"), "heading");
    header->addWidget(title);
    auto *visible_count = label({}, "muted");
    header->addWidget(visible_count, 1);
    auto *sort = new QComboBox;
    sort->addItems({QCoreApplication::translate("Fora.Deck", "By name"),
                    QCoreApplication::translate("Fora.Deck", "Recent launches"),
                    QCoreApplication::translate("Fora.Deck", "Favorites first"),
                    QCoreApplication::translate("Fora.Deck", "By tags"),
                    QCoreApplication::translate("Fora.Deck", "By status")});
    sort->setObjectName("library_sort");
    sort->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Application sort order"));
    sort->setCurrentIndex(qBound(0, service->settings.value("library/sort", 0).toInt(), 4));
    const auto refresh_sort_icons = [sort] {
        const auto icon = appearance::icon("sort");
        for (int index = 0; index < sort->count(); ++index)
            sort->setItemIcon(index, icon);
    };
    QObject::connect(service, &DesktopService::appearance_changed, sort, refresh_sort_icons, Qt::QueuedConnection);
    QObject::connect(service, &DesktopService::theme_images_changed, sort, refresh_sort_icons);
    refresh_sort_icons();
    const auto stored_order = [service](const QString &key) {
        return service->settings.value(key, 0).toInt() == 1 ? Qt::DescendingOrder : Qt::AscendingOrder;
    };
    const auto order = stored_order("library/sort_order");
    const auto previous_sort = std::make_shared<std::pair<int, Qt::SortOrder>>(
        qBound(0, service->settings.value("library/sort_before_favorites", 0).toInt(), 4),
        stored_order("library/order_before_favorites"));
    service->filter.set_sort_mode(sort->currentIndex(), order);
    QObject::connect(sort, &QComboBox::currentIndexChanged, widget,
                     [=](const int index) { service->filter.set_sort_mode(index); });
    auto *favorites = new SelectionButton(QString{});
    favorites->setProperty("appearance_icon", "favorite");
    favorites->setProperty("quiet", true);
    favorites->setObjectName("favorites_first");
    favorites->setAccessibleName(sort->itemText(2));
    favorites->setToolTip(favorites->accessibleName());
    favorites->setProperty("icon_only", true);
    favorites->setFixedWidth(appearance::scaled(service->settings, 44));
    favorites->setIcon(appearance::icon("favorite"));
    header->addWidget(favorites);
    QObject::connect(favorites, &QPushButton::clicked, widget, [=](bool checked) {
        if (checked)
            service->filter.set_sort_mode(2);
        else
            service->filter.set_sort_mode(previous_sort->first, previous_sort->second);
    });
    header->addWidget(sort);
    auto *library_actions = button({}, "quiet", "more");
    library_actions->setObjectName("library_actions");
    library_actions->setProperty("icon_only", true);
    library_actions->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Library actions"));
    library_actions->setToolTip(library_actions->accessibleName());
    auto *library_menu = new QMenu(library_actions);
    auto *view_group = new QActionGroup(library_menu);
    auto *list_action = library_menu->addAction(QCoreApplication::translate("Fora.Deck", "List"));
    auto *cards_action = library_menu->addAction(QCoreApplication::translate("Fora.Deck", "Cards"));
    cards_action->setObjectName("library_cards");
    for (auto *action : {list_action, cards_action}) {
        action->setCheckable(true);
        view_group->addAction(action);
    }
    (service->settings.value("library/view", 0).toInt() > 0 ? cards_action : list_action)->setChecked(true);
    library_menu->addSeparator();
    for (const auto &id : {"library_health", "refresh_availability", "discover", "undo_removal"})
        library_menu->addAction(context.actions.value(id));
    auto *report = library_menu->addAction(QCoreApplication::translate("Fora.Deck", "Scan report"));
    QObject::connect(library_menu, &QMenu::aboutToShow, widget,
                     [=] { report->setEnabled(!service->discovery_report().isEmpty()); });
    library_actions->setMenu(library_menu);
    header->addWidget(library_actions);
    root->addLayout(header);
    auto *progress = context.registry->create("discovery_progress", context, widget);
    root->addWidget(progress);
    QObject::connect(report, &QAction::triggered, widget, [=] { show_scan_report(context, widget); });
    auto *stack_widget = new QWidget;
    auto *stack = new QStackedLayout(stack_widget);
    auto *view = new BackgroundView<ApplicationList>(service);
    view->setObjectName("application_list");
    view->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Applications"));
    view->setModel(&service->filter);
    view->setItemDelegate(new ApplicationDelegate(view));
    view->setRootIsDecorated(false);
    view->setUniformRowHeights(true);
    view->setAllColumnsShowFocus(true);
    view->setSelectionBehavior(QAbstractItemView::SelectRows);
    view->setSelectionMode(QAbstractItemView::ExtendedSelection);
    view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    view->setMouseTracking(true);
    view->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    view->header()->setStretchLastSection(false);
    view->header()->setMinimumSectionSize(70);
    view->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    view->header()->setSectionResizeMode(1, QHeaderView::Interactive);
    view->header()->setSectionResizeMode(2, QHeaderView::Fixed);
    view->header()->setSectionsClickable(true);
    view->header()->setHighlightSections(false);
    const auto update_indicator = [=](int mode, Qt::SortOrder direction) {
        if (mode != 2)
            *previous_sort = {mode, direction};
        favorites->setProperty("appearance_icon", mode == 2 ? "favorite_filled" : "favorite");
        favorites->setChecked(mode == 2);
        view->header()->setSortIndicatorShown(mode != 1 && mode != 2);
        view->header()->setSortIndicator(service->filter.sortColumn(), direction);
    };
    update_indicator(sort->currentIndex(), order);
    view->header()->setCursor(Qt::PointingHandCursor);
    const auto sort_column = [=](const int column) {
        if (column < 0 || column >= service->filter.columnCount())
            return;
        const auto mode = column == 1 ? 3 : column == 2 ? 4 : 0;
        const auto direction = sort->currentIndex() == mode && service->filter.sortOrder() == Qt::AscendingOrder
                                   ? Qt::DescendingOrder
                                   : Qt::AscendingOrder;
        service->filter.set_sort_mode(mode, direction);
    };
    QObject::connect(view->header(), &QHeaderView::sectionClicked, widget, sort_column);
    QObject::connect(view->header(), &QHeaderView::sectionDoubleClicked, widget, sort_column);
    QObject::connect(
        &service->filter, &LibraryFilter::sort_changed, widget, [=](const int mode, const Qt::SortOrder direction) {
            const QSignalBlocker blocker(sort);
            sort->setCurrentIndex(mode);
            update_indicator(mode, direction);
            if (service->profile_busy() || service->restart_required())
                return;
            if (mode == 2) {
                service->settings.setValue("library/sort_before_favorites", previous_sort->first);
                service->settings.setValue("library/order_before_favorites", static_cast<int>(previous_sort->second));
            }
            service->settings.setValue("library/sort", mode);
            service->settings.setValue("library/sort_order", static_cast<int>(direction));
        });
    view->setContextMenuPolicy(Qt::CustomContextMenu);
    stack->addWidget(view);
    auto *cards = new BackgroundView<QListView>(service);
    cards->setObjectName("application_cards");
    cards->setAccessibleName(view->accessibleName());
    cards->setProperty("cards", true);
    cards->setModel(&service->filter);
    cards->setSelectionModel(view->selectionModel());
    cards->setItemDelegate(new ApplicationDelegate(cards));
    cards->setViewMode(QListView::IconMode);
    cards->setResizeMode(QListView::Adjust);
    cards->setMovement(QListView::Static);
    cards->setSelectionMode(QAbstractItemView::ExtendedSelection);
    cards->setSelectionBehavior(QAbstractItemView::SelectRows);
    cards->setEditTriggers(QAbstractItemView::NoEditTriggers);
    cards->setMouseTracking(true);
    cards->setContextMenuPolicy(Qt::CustomContextMenu);
    cards->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    stack->addWidget(cards);
    auto *empty = new BackgroundFrame(service, "library");
    auto *empty_layout = new QVBoxLayout(empty);
    empty_layout->addStretch();
    auto *empty_title = label(QCoreApplication::translate("Fora.Deck", "Loading the library…"), "subheading");
    empty_title->setAlignment(Qt::AlignCenter);
    empty_layout->addWidget(empty_title);
    auto *hint = label("", "muted");
    hint->setAlignment(Qt::AlignCenter);
    empty_layout->addWidget(hint);
    auto *empty_actions = new QWidget;
    auto *empty_actions_layout = new QVBoxLayout(empty_actions);
    empty_actions_layout->setContentsMargins(0, 0, 0, 0);
    empty_actions_layout->setSpacing(12);
    auto *find_file = button(QCoreApplication::translate("Fora.Deck", "Find a file"), "primary", "search");
    find_file->setObjectName("library_find_file");
    empty_actions_layout->addWidget(find_file);
    QObject::connect(find_file, &QPushButton::clicked, widget, [=] {
        if (service->files->is_enabled())
            service->set_searching_files(true);
        else
            service->setup_file_search(context.window);
    });
    auto *check_folder = button(QCoreApplication::translate("Fora.Deck", "Check a folder"), "quiet", "database");
    check_folder->setObjectName("library_check_folder");
    empty_actions_layout->addWidget(check_folder);
    QObject::connect(check_folder, &QPushButton::clicked, widget, [=] { service->navigate("archive"); });
    empty_actions_layout->addWidget(action_button(context.actions.value("discover")));
    empty_layout->addWidget(empty_actions, 0, Qt::AlignHCenter);
    auto *reset_filters = button(QCoreApplication::translate("Fora.Deck", "Clear all filters"));
    reset_filters->setEnabled(false);
    empty_layout->addWidget(reset_filters, 0, Qt::AlignHCenter);
    QObject::connect(reset_filters, &QPushButton::clicked, widget, [=] {
        service->clear_filters();
        if (auto *input = context.window->findChild<QLineEdit *>("search_input"))
            input->setFocus();
    });
    hint->setWordWrap(true);
    hint->setTextFormat(Qt::PlainText);
    hint->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto *recovery_actions = new QWidget;
    auto *recovery_layout = new QVBoxLayout(recovery_actions);
    auto *retry = new QPushButton(QCoreApplication::translate("Fora.Deck", "Retry"));
    auto *profile = new QPushButton(QCoreApplication::translate("Fora.Deck", "Open profile folder"));
    auto *restore = new QPushButton(QCoreApplication::translate("Fora.Deck", "Restore database backup…"));
    auto *restore_profile = new QPushButton(QCoreApplication::translate("Fora.Deck", "Restore complete profile…"));
    auto *restart = new QPushButton(QCoreApplication::translate("Fora.Deck", "Restart Fora.Deck"));
    recovery_layout->addWidget(retry);
    recovery_layout->addWidget(profile);
    recovery_layout->addWidget(restore);
    recovery_layout->addWidget(restore_profile);
    root->addWidget(restart);
    empty_layout->addWidget(recovery_actions, 0, Qt::AlignHCenter);
    QObject::connect(retry, &QPushButton::clicked, service, &DesktopService::retry_library);
    QObject::connect(profile, &QPushButton::clicked, service, &DesktopService::open_profile_folder);
    QObject::connect(restore, &QPushButton::clicked, widget, [=] {
        const auto path =
            QFileDialog::getOpenFileName(widget, QCoreApplication::translate("Fora.Deck", "Select a SQLite backup"),
                                         QFileInfo(service->library_path()).absolutePath());
        if (path.isEmpty())
            return;
        QMessageBox confirmation(
            QMessageBox::Question, QCoreApplication::translate("Fora.Deck", "Restore library"),
            QCoreApplication::translate("Fora.Deck",
                                        "Replace only the database with this SQLite backup? Settings are not restored. "
                                        "The current database files will be preserved."),
            QMessageBox::Yes | QMessageBox::No, widget);
        confirmation.setProperty("foradeckPluginProtected", true);
        confirmation.setDefaultButton(QMessageBox::No);
        if (confirmation.exec() == QMessageBox::Yes)
            service->restore_library(path);
    });
    QObject::connect(restore_profile, &QPushButton::clicked, widget, [=] { select_profile_restore(context, widget); });
    QObject::connect(restart, &QPushButton::clicked, service, &DesktopService::restart_application);
    const auto update_recovery = [=] {
        const bool allowed = !service->profile_busy() && !service->restart_required();
        retry->setEnabled(allowed);
        restore->setEnabled(allowed && !service->library_path().isEmpty());
        restore_profile->setEnabled(allowed && !service->is_discovering() && !service->is_scenario_active());
        restart->setVisible(service->restart_required());
        restart->setEnabled(!service->profile_busy());
    };
    QObject::connect(service, &DesktopService::profile_state_changed, widget, update_recovery);
    QObject::connect(service, &DesktopService::discovery_changed, widget, update_recovery);
    QObject::connect(service, &DesktopService::scenario_changed, widget, [=] { update_recovery(); });
    update_recovery();
    empty_layout->addStretch();
    stack->addWidget(empty);
    auto *library_transition = new PageTransition(stack_widget);
    root->addWidget(library_transition, 1);
    auto *footer = new AdaptiveToolbar;
    auto *shortcut_hint = label({}, "caption");
    const auto update_shortcut_hint = [=] {
        const auto *search_input = context.window->findChild<SearchInput *>("search_input");
        QStringList hints{QCoreApplication::translate("Fora.Deck", "↑↓  Select")};
        for (const auto &id : {"launch", "focus_search"}) {
            if (id == QLatin1String("focus_search") && search_input && search_input->shortcut_hint_visible())
                continue;
            const auto *action = context.actions.value(id);
            if (!action->shortcut().isEmpty())
                hints.append(action->shortcut().toString(QKeySequence::NativeText) + "  " + action->text());
        }
        shortcut_hint->setText(hints.join("     "));
    };
    if (auto *search_input = context.window->findChild<SearchInput *>("search_input"))
        QObject::connect(search_input, &SearchInput::hint_visibility_changed, shortcut_hint, update_shortcut_hint);
    for (const auto &id : {"launch", "remove_application", "focus_search"})
        QObject::connect(context.actions.value(id), &QAction::changed, shortcut_hint, update_shortcut_hint);
    update_shortcut_hint();
    footer->addWidget(shortcut_hint, 1);
    auto *details = action_button(context.actions.value("details"), true);
    footer->addWidget(details);
    auto *selection_tools = footer;
    auto *selected_count = label({});
    selection_tools->addWidget(selected_count, 1);
    auto *clear_selection = button(QCoreApplication::translate("Fora.Deck", "Clear selection"));
    selection_tools->addWidget(clear_selection);
    auto *application_tags = action_button(context.actions.value("bulk_edit"));
    auto *bulk_remove = action_button(context.actions.value("remove_application"));
    selection_tools->addWidget(application_tags);
    selection_tools->addWidget(bulk_remove);
    root->addLayout(selection_tools);
    const auto synchronize_selection = [=] {
        QVector<qint64> ids;
        for (const auto &index : view->selectionModel()->selectedIndexes())
            if (index.column() == 0)
                ids.append(index.data(LibraryModel::id_role).toLongLong());
        // Extend partial card selections without splitting Ctrl+A into one range per application.
        QItemSelection partial;
        for (const auto &range : view->selectionModel()->selection())
            if (range.left() == 0 && range.width() < view->model()->columnCount())
                partial.append(range);
        if (!partial.isEmpty()) {
            const QSignalBlocker blocker(view->selectionModel());
            view->selectionModel()->select(partial, QItemSelectionModel::Select | QItemSelectionModel::Rows);
        }
        service->select_applications(ids);
        const auto current_id = view->currentIndex().data(LibraryModel::id_role).toLongLong();
        service->select(ids.contains(current_id) ? current_id : ids.value(0));
        selected_count->setText(QCoreApplication::translate("Fora.Deck", "Selected applications: %1").arg(ids.size()));
        clear_selection->setVisible(!ids.isEmpty());
        const bool multiple = ids.size() >= 2;
        selected_count->setVisible(multiple);
        application_tags->setVisible(multiple);
        bulk_remove->setVisible(multiple);
        shortcut_hint->setVisible(!multiple);
        details->setVisible(!multiple);
    };
    auto resetting = std::make_shared<bool>(false);
    auto top_application = std::make_shared<qint64>(0);
    auto scroll_position = std::make_shared<int>(0);
    QObject::connect(&service->filter, &QAbstractItemModel::modelAboutToBeReset, widget, [=] {
        *resetting = true;
        auto *active = cards_action->isChecked() ? static_cast<QAbstractItemView *>(cards) : view;
        *top_application = active->indexAt(QPoint(8, 8)).data(LibraryModel::id_role).toLongLong();
        *scroll_position = active->verticalScrollBar()->value();
    });
    QObject::connect(view->selectionModel(), &QItemSelectionModel::selectionChanged, widget, [=] {
        if (!*resetting)
            synchronize_selection();
    });
    QObject::connect(clear_selection, &QPushButton::clicked, widget, [=] {
        view->selectionModel()->clear();
        service->select(0);
        synchronize_selection();
    });
    auto update = [=] {
        const bool has_rows = service->filter.rowCount() > 0;
        visible_count->setText(QString::number(service->filter.rowCount()));
        const bool no_apps = service->is_ready() && service->model.rowCount() == 0;
        const auto *previous_page = stack->currentWidget();
        stack->setCurrentWidget(has_rows ? (cards_action->isChecked() ? static_cast<QWidget *>(cards) : view) : empty);
        empty_actions->setVisible(no_apps);
        reset_filters->hide();
        const bool failed = !service->is_ready() && !service->is_opening() && !service->library_error().isEmpty();
        recovery_actions->setVisible(failed || service->restart_required());
        update_recovery();
        if (no_apps && empty_layout->indexOf(progress) < 0) {
            root->removeWidget(progress);
            empty_layout->insertWidget(empty_layout->count() - 1, progress);
            progress->show();
        } else if (!no_apps && root->indexOf(progress) < 0) {
            empty_layout->removeWidget(progress);
            root->insertWidget(1, progress);
            progress->show();
        }
        if (!service->is_ready()) {
            empty_title->setText(failed ? QCoreApplication::translate("Fora.Deck", "Could not open the library")
                                        : QCoreApplication::translate("Fora.Deck", "Loading the library…"));
            hint->setText(failed ? service->library_error() + '\n' + QDir::toNativeSeparators(service->library_path())
                                 : QString{});
        } else {
            empty_title->setText(no_apps ? QCoreApplication::translate("Fora.Deck", "Find files and applications")
                                         : QCoreApplication::translate("Fora.Deck", "No results"));
            hint->setText(
                no_apps ? QCoreApplication::translate("Fora.Deck",
                                                      "Search screenshots by text or add installed applications.")
                        : QCoreApplication::translate("Fora.Deck", "Change the query or select another section."));
        }
        if (previous_page != stack->currentWidget())
            library_transition->start();
        if (!has_rows) {
            *resetting = false;
            view->selectionModel()->clear();
            synchronize_selection();
            service->select(0);
            return;
        }
        QModelIndex target;
        for (int row = 0; row < service->filter.rowCount(); ++row) {
            const auto index = service->filter.index(row, 0);
            if (index.data(LibraryModel::id_role).toLongLong() == service->selection()) {
                target = index;
                break;
            }
        }
        if (!target.isValid())
            target = service->filter.index(0, 0);
        if (*resetting) {
            const QSignalBlocker blocker(view->selectionModel());
            const auto &ids = service->selections();
            const QSet<qint64> selected(ids.cbegin(), ids.cend());
            QItemSelection restored;
            const int last_column = service->filter.columnCount() - 1;
            const int count = selected.isEmpty() ? 0 : service->filter.rowCount();
            int first = -1;
            for (int row = 0; row <= count; ++row) {
                const auto index = row < count ? service->filter.index(row, 0) : QModelIndex{};
                if (index.isValid() && selected.contains(index.data(LibraryModel::id_role).toLongLong())) {
                    if (first < 0)
                        first = row;
                } else if (first >= 0) {
                    restored.select(service->filter.index(first, 0), service->filter.index(row - 1, last_column));
                    first = -1;
                }
            }
            view->selectionModel()->select(restored, QItemSelectionModel::Select);
            *resetting = false;
        }
        if (view->currentIndex().siblingAtColumn(0) != target)
            view->selectionModel()->setCurrentIndex(target, QItemSelectionModel::NoUpdate);
        if (view->selectionModel()->selectedIndexes().isEmpty())
            view->selectionModel()->select(target, QItemSelectionModel::Select | QItemSelectionModel::Rows);
        service->select(target.data(LibraryModel::id_role).toLongLong());
        synchronize_selection();
    };
    QObject::connect(view->selectionModel(), &QItemSelectionModel::currentChanged, widget,
                     [=](const QModelIndex &index) {
                         if (index.isValid() && view->selectionModel()->isSelected(index.siblingAtColumn(0)))
                             service->select(index.data(LibraryModel::id_role).toLongLong());
                         else if (!*resetting)
                             service->select(service->selections().value(0));
                     });
    QObject::connect(view, &QTreeView::doubleClicked, widget, [=](const QModelIndex &index) {
        service->launch(index.data(LibraryModel::id_role).toLongLong());
    });
    QObject::connect(view, &QTreeView::customContextMenuRequested, widget, [=](const QPoint &position) {
        const auto index = view->indexAt(position);
        if (!index.isValid())
            return;
        if (!view->selectionModel()->isSelected(index.siblingAtColumn(0)))
            view->setCurrentIndex(index);
        else
            view->selectionModel()->setCurrentIndex(index, QItemSelectionModel::NoUpdate);
        service->select(index.data(LibraryModel::id_role).toLongLong());
        auto *menu_widget = context.registry->create("application_menu", context, view);
        if (auto *menu = qobject_cast<QMenu *>(menu_widget))
            menu->exec(view->viewport()->mapToGlobal(position));
        delete menu_widget;
    });
    QObject::connect(cards_action, &QAction::toggled, widget, [=](bool mode) {
        service->settings.setValue("library/view", mode ? 1 : 0);
        update();
        auto *active = mode ? static_cast<QAbstractItemView *>(cards) : view;
        active->scrollTo(view->currentIndex());
        active->setFocus();
    });
    QObject::connect(cards, &QListView::doubleClicked, widget, [=](const QModelIndex &index) {
        service->launch(index.data(LibraryModel::id_role).toLongLong());
    });
    QObject::connect(cards, &QListView::customContextMenuRequested, widget, [=](const QPoint &position) {
        const auto index = cards->indexAt(position);
        if (!index.isValid())
            return;
        if (!cards->selectionModel()->isSelected(index))
            cards->setCurrentIndex(index);
        else
            cards->selectionModel()->setCurrentIndex(index, QItemSelectionModel::NoUpdate);
        service->select(index.data(LibraryModel::id_role).toLongLong());
        auto *menu_widget = context.registry->create("application_menu", context, cards);
        if (auto *menu = qobject_cast<QMenu *>(menu_widget))
            menu->exec(cards->viewport()->mapToGlobal(position));
        delete menu_widget;
    });
    QObject::connect(service, &DesktopService::catalog_changed, widget, update);
    QObject::connect(&service->filter, &QAbstractItemModel::rowsRemoved, widget, update);
    QObject::connect(&service->filter, &QAbstractItemModel::rowsInserted, widget, update);
    QObject::connect(&service->filter, &QAbstractItemModel::modelReset, widget, update);
    QObject::connect(&service->filter, &QAbstractItemModel::modelReset, widget, [=] {
        auto *active = cards_action->isChecked() ? static_cast<QAbstractItemView *>(cards) : view;
        active->doItemsLayout();
        active->verticalScrollBar()->setValue(*scroll_position);
        for (int row = 0; *top_application && row < service->filter.rowCount(); ++row) {
            const auto index = service->filter.index(row, 0);
            if (index.data(LibraryModel::id_role).toLongLong() == *top_application) {
                active->scrollTo(index, QAbstractItemView::PositionAtTop);
                break;
            }
        }
    });
    QObject::connect(&service->filter, &QAbstractItemModel::layoutChanged, widget, update);
    QObject::connect(service, &DesktopService::navigation_changed, widget, [=] {
        title->setText(service->section() == "favorites" ? QCoreApplication::translate("Fora.Deck", "Favorites")
                       : service->section() == "running"
                           ? QCoreApplication::translate("Fora.Deck", "Running applications")
                           : QCoreApplication::translate("Fora.Deck", "Library"));
        update();
    });
    update();
    apply_plugin_region(service, "library", widget,
                        {{"toolbar", header},
                         {"progress", root->itemAt(root->indexOf(progress))},
                         {"results", root->itemAt(root->indexOf(library_transition))},
                         {"footer", selection_tools}});
    return scrollable_results(widget, view, cards);
}

class LaunchTargetText final : public QTextEdit {
    static constexpr char16_t soft_break = u'\u200b';
    QString target;
    bool target_is_path = false;
    bool added_breaks = false;

protected:
    QMimeData *createMimeDataFromSelection() const override {
        auto *data = new QMimeData;
        auto selected = textCursor().selectedText();
        if (added_breaks)
            selected.remove(soft_break);
        data->setText(selected);
        return data;
    }

public:
    void set_target(const QString &value, bool local_path) {
        if (value == target && local_path == target_is_path)
            return;
        target = value;
        target_is_path = local_path;
        setToolTip(value);
        auto display = value;
        // Qt can break at a drive colon but doesn't treat backslashes as word boundaries.
        added_breaks = local_path && QDir::separator() == u'\\' && !value.contains(soft_break);
        if (added_breaks)
            display.replace(u'\\', QStringLiteral("\\\u200b"));
        setPlainText(display);
        // QTextEdit can carry the selected filename's emphasis into the next target.
        auto cursor = textCursor();
        cursor.select(QTextCursor::Document);
        cursor.setCharFormat(QTextCharFormat{});
        if (!local_path)
            return;
        const auto start = display.lastIndexOf(QDir::separator()) + 1;
        cursor.movePosition(QTextCursor::End);
        cursor.setPosition(static_cast<int>(start + (added_breaks && start > 0 ? 1 : 0)), QTextCursor::KeepAnchor);
        QTextCharFormat emphasis;
        emphasis.setFontWeight(QFont::DemiBold);
        cursor.mergeCharFormat(emphasis);
    }
};

QWidget *details(const ui_context &context, QWidget *const parent) {
    auto *service = static_cast<DesktopService *>(context.service);
    auto *contents = new QWidget;
    auto *root = new QVBoxLayout(contents);
    root->setContentsMargins(20, 20, 20, 20);
    root->setSpacing(10);
    auto *icon = new QLabel;
    icon->setFixedSize(appearance::scaled(service->settings, 56), appearance::scaled(service->settings, 56));
    auto *name = label(QCoreApplication::translate("Fora.Deck", "Select an application"), "application_title");
    auto *status = label("", "muted");
    auto *identity = new QHBoxLayout;
    identity->setSpacing(12);
    identity->addWidget(icon, 0, Qt::AlignTop);
    auto *identity_text = new QVBoxLayout;
    identity_text->setSpacing(4);
    identity_text->addWidget(name);
    identity_text->addWidget(status);
    identity->addLayout(identity_text, 1);
    auto *favorite = new FavoriteButton;
    favorite->setObjectName("inspector_favorite");
    favorite->setProperty("quiet", true);
    favorite->setProperty("icon_only", true);
    auto *favorite_action = context.actions.value("favorite");
    const auto refresh_favorite = [=] {
        favorite->setIcon(favorite_action->icon());
        favorite->setAccessibleName(favorite_action->text());
        favorite->setToolTip(favorite_action->text());
        favorite->setEnabled(favorite_action->isEnabled());
        const auto size = appearance::scaled(service->settings, 20);
        favorite->setIconSize({size, size});
    };
    QObject::connect(favorite_action, &QAction::changed, favorite, refresh_favorite);
    refresh_favorite();
    QObject::connect(favorite, &QPushButton::clicked, favorite, [=] {
        const auto *record = service->selected();
        favorite->clear_burst();
        favorite->pending_request = 0;
        favorite->pending_application = record && !record->favorite ? record->id : 0;
        favorite_action->trigger();
        if (favorite->pending_application)
            favorite->pending_request = favorite_action->property("favorite_request_id").toULongLong();
    });
    QObject::connect(service, &DesktopService::selection_changed, favorite, [=] {
        if (service->selection() != favorite->pending_application) {
            favorite->pending_request = 0;
            favorite->clear_burst();
        }
    });
    QObject::connect(service, &DesktopService::application_saved, favorite, [=](quint64 request, qint64 id) {
        if (request != favorite->pending_request)
            return;
        favorite->pending_request = 0;
        const auto *selected = service->selected();
        if (favorite->isVisible() && id == favorite->pending_application && selected && selected->id == id &&
            selected->favorite && favorite_action->property("favorite_request_id").toULongLong() == request)
            favorite->play_burst();
    });
    QObject::connect(service, &DesktopService::operation_changed, favorite, [=](const operation_result &result) {
        if (result.state != operation_state::loading && result.id == favorite->pending_request)
            favorite->pending_request = 0;
    });
    favorite->setFixedWidth(appearance::scaled(service->settings, 36));
    auto *identity_tools = new QHBoxLayout;
    identity_tools->addWidget(label(QCoreApplication::translate("Fora.Deck", "Details"), "subheading"), 1);
    identity_tools->addWidget(favorite);
    auto *more = button(QCoreApplication::translate("Fora.Deck", "More actions"), "quiet", "more");
    more->setText({});
    more->setProperty("icon_only", true);
    more->setFixedWidth(appearance::scaled(service->settings, 36));
    more->setToolTip(QCoreApplication::translate("Fora.Deck", "More actions"));
    more->setAccessibleName(QCoreApplication::translate("Fora.Deck", "More actions"));
    identity_tools->addWidget(more);
    root->addLayout(identity_tools);
    QObject::connect(more, &QPushButton::clicked, contents, [=] {
        auto *menu = qobject_cast<QMenu *>(context.registry->create("application_menu", context, contents));
        if (menu) {
            menu->exec(more->mapToGlobal(QPoint(0, more->height())));
            menu->deleteLater();
        }
    });
    root->addLayout(identity);
    auto *launch = action_button(context.actions.value("launch"));
    launch->setProperty("primary", true);
    root->addWidget(launch);
    auto *terminate = action_button(context.actions.value("terminate"));
    terminate->setProperty("danger", true);
    root->addWidget(terminate);
    auto *process_usage = new UsageCharts(UsageCharts::scope::application);
    process_usage->setObjectName("application_process_usage");
    process_usage->setAccessibleDescription(QCoreApplication::translate(
        "Fora.Deck",
        "CPU is a percentage of total processor capacity. RAM is the sum of resident memory of matching processes."));
    root->addWidget(process_usage);
    const auto show_usage = [=](const app_record *record, qint64 time) {
        process_usage->set_application(service->restart_required() ? nullptr : record,
                                       service->settings.value("monitoring/cpu", true).toBool(),
                                       service->settings.value("monitoring/memory", true).toBool(), time);
    };
    QObject::connect(service, &DesktopService::processes_sampled, process_usage, [=](qint64 time) {
        if (process_usage->isVisible())
            show_usage(service->selected(), time);
    });
    root->addSpacing(8);
    auto *activity = new QHBoxLayout;
    activity->setSpacing(16);
    const auto metric = [=](const QString &caption, const QString &id, int stretch) {
        auto *column = new QVBoxLayout;
        column->setSpacing(4);
        column->addWidget(label(caption, "caption"));
        auto *value = label({}, "subheading");
        value->setObjectName(id);
        value->setAccessibleName(caption);
        value->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        column->addWidget(value);
        activity->addLayout(column, stretch);
        return value;
    };
    auto *launch_count =
        metric(QCoreApplication::translate("Fora.Deck", "Opens via Fora.Deck"), "inspector_launch_count", 2);
    launch_count->setToolTip(
        QCoreApplication::translate("Fora.Deck", "Includes switching to an application already running."));
    auto *last_launch =
        metric(QCoreApplication::translate("Fora.Deck", "Last opened via Fora.Deck"), "inspector_last_launch", 2);
    root->addLayout(activity);
    root->addSpacing(8);
    auto *shortcut_row = new QHBoxLayout;
    auto *shortcut_caption = label(QCoreApplication::translate("Fora.Deck", "Global hotkey"), "muted");
    shortcut_row->addWidget(shortcut_caption, 1);
    auto *shortcut = label({});
    shortcut->setObjectName("inspector_shortcut");
    shortcut->setAccessibleName(shortcut_caption->text());
    shortcut_row->addWidget(shortcut);
    root->addLayout(shortcut_row);
    const auto refresh_shortcut = [=] {
        const auto sequence = service->target_shortcut(false, service->selection());
        shortcut->setText(sequence.isEmpty() ? QCoreApplication::translate("Fora.Deck", "Not assigned")
                                             : sequence.toString(QKeySequence::NativeText));
    };
    QObject::connect(service, &DesktopService::target_shortcuts_changed, contents, refresh_shortcut);
    QObject::connect(service, &DesktopService::selection_changed, contents, refresh_shortcut);
    refresh_shortcut();
    root->addSpacing(8);
    auto *tag_header = new QHBoxLayout;
    tag_header->addWidget(label(QCoreApplication::translate("Fora.Deck", "Tags"), "subheading"), 1);
    auto *edit_tags = action_button(context.actions.value("edit_application"), true,
                                    QCoreApplication::translate("Fora.Deck", "Edit"));
    edit_tags->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Edit application tags"));
    tag_header->addWidget(edit_tags);
    root->addLayout(tag_header);
    auto *tags = label("—", "muted");
    root->addWidget(tags);
    auto *aliases = label({}, "muted");
    root->addWidget(aliases);
    root->addSpacing(8);
    auto *path_panel = new QFrame;
    path_panel->setObjectName("inspector_location");
    auto *path_layout = new QVBoxLayout(path_panel);
    path_layout->setContentsMargins(12, 12, 12, 12);
    path_layout->setSpacing(6);
    auto *path_caption = label(QCoreApplication::translate("Fora.Deck", "Application path"), "subheading");
    path_layout->addWidget(path_caption);
    auto *path = new LaunchTargetText;
    path->setObjectName("inspector_application_path");
    path->setReadOnly(true);
    path->setFrameShape(QFrame::NoFrame);
    path->setLineWrapMode(QTextEdit::WidgetWidth);
    path->setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    path->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    path->setTabChangesFocus(true);
    path->document()->setDocumentMargin(2);
    path->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
    path->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Application path"));
    path->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    path->setMinimumWidth(0);
    QObject::connect(path->document()->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged, path,
                     [=](const QSizeF &size) {
                         path->setFixedHeight(qBound(path->fontMetrics().height() + 6, qCeil(size.height()) + 2,
                                                     path->fontMetrics().lineSpacing() * 5 + 6));
                     });
    path_layout->addWidget(path);
    root->addWidget(path_panel);
    auto *recover_path = button(QCoreApplication::translate("Fora.Deck", "Locate application…"));
    root->addWidget(recover_path);
    QObject::connect(recover_path, &QPushButton::clicked, contents, [=] {
        if (const auto *record = service->selected())
            select_application_replacement(service, *record, contents);
    });
    auto *arguments = label("", "muted");
    arguments->setTextInteractionFlags(Qt::TextSelectableByMouse);
    root->addWidget(arguments);
    auto *copy_arguments = action_button(context.actions.value("copy_arguments"), true);
    root->addWidget(copy_arguments);
    // Long paths and arguments must wrap within the pane, not widen its scroll contents.
    for (auto *text : {name, status, tags, aliases, arguments}) {
        auto policy = text->sizePolicy();
        policy.setHorizontalPolicy(QSizePolicy::Ignored);
        text->setSizePolicy(policy);
        text->setMinimumWidth(0);
    }
    root->addSpacing(8);
    auto *profile_actions = new QWidget;
    auto *profile_layout = new QVBoxLayout(profile_actions);
    profile_layout->setContentsMargins(0, 0, 0, 0);
    auto *profiles = new QComboBox;
    profiles->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Browser launch profile"));
    profile_layout->addWidget(profiles);
    auto *launch_selected_profile = button(QCoreApplication::translate("Fora.Deck", "Launch selected profile"));
    profile_layout->addWidget(launch_selected_profile);
    auto *default_profile = button(QCoreApplication::translate("Fora.Deck", "Set as default"));
    profile_layout->addWidget(default_profile);
    root->insertWidget(root->indexOf(launch) + 1, profile_actions);
    QObject::connect(launch_selected_profile, &QPushButton::clicked, contents, [=] {
        if (const auto *record = service->selected())
            service->request_launch_profile(record->id, profiles->currentData().toString().isEmpty()
                                                            ? QString("configured")
                                                            : profiles->currentData().toString());
    });
    QObject::connect(default_profile, &QPushButton::clicked, contents, [=] {
        if (const auto *record = service->selected())
            service->set_application_default_profile(record->id, profiles->currentData().toString());
    });
    root->addWidget(label(QCoreApplication::translate("Fora.Deck", "Quick actions"), "subheading"));
    const auto quick_action = [=](QAction *action, const QString &title = QString{}) {
        auto *row = new QWidget;
        auto *layout = new AdaptiveToolbar;
        layout->setSpacing(2);
        row->setLayout(layout);
        auto *control = action_button(action, true, title);
        control->setObjectName("inspector_" + action->objectName());
        layout->addWidget(control, 1);
        auto *hint = label({}, "key_hint");
        hint->setObjectName(control->objectName() + "_hint");
        hint->setWordWrap(false);
        hint->setAlignment(Qt::AlignCenter);
        hint->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        layout->addWidget(hint);
        const auto refresh = [=] {
            hint->setText(action->shortcut().toString(QKeySequence::NativeText));
            hint->setVisible(!hint->text().isEmpty());
            hint->setEnabled(action->isEnabled());
        };
        QObject::connect(action, &QAction::changed, row, refresh);
        refresh();
        root->addWidget(row);
        return row;
    };
    auto *folder = quick_action(context.actions.value("open_folder"));
    quick_action(context.actions.value("copy_path"));
    quick_action(context.actions.value("new_instance"), QCoreApplication::translate("Fora.Deck", "New instance"));
    root->addStretch();
    root->addWidget(action_button(context.actions.value("edit_application")));
    auto *separator = new QFrame;
    separator->setObjectName("inspector_separator");
    separator->setFixedHeight(1);
    root->addWidget(separator);
    auto *installed = button(QCoreApplication::translate("Fora.Deck", "Manage installation"), "quiet", "settings");
    installed->setObjectName("manage_installation");
    const bool management_available = installation_manager::available();
    installed->setToolTip(
        management_available
            ? QCoreApplication::translate(
                  "Fora.Deck", "Open the system list of installed applications to manage or uninstall a program.")
            : QCoreApplication::translate("Fora.Deck", "No supported system software manager was found."));
    QObject::connect(installed, &QPushButton::clicked, contents, [=] {
        if (!installation_manager::open())
            service->notify(QCoreApplication::translate("Fora.Deck", "Could not open the system software manager."));
    });
    root->addWidget(installed);
    auto *remove = action_button(context.actions.value("remove_application"));
    remove->setProperty("danger", true);
    remove->setProperty("quiet", true);
    root->addWidget(remove);
    auto *container = new QWidget;
    auto *pages = new QStackedLayout(container);
    pages->setContentsMargins(0, 0, 0, 0);
    pages->addWidget(contents);
    auto *file_contents = new QWidget;
    file_contents->setObjectName("file_details");
    auto *file_layout = new QVBoxLayout(file_contents);
    file_layout->setContentsMargins(20, 20, 20, 20);
    file_layout->setSpacing(10);
    auto *file_icon = new QLabel;
    auto *file_name = label({}, "application_title");
    auto *file_status = label({}, "muted");
    file_status->setTextFormat(Qt::PlainText);
    auto *file_identity = new QHBoxLayout;
    file_identity->setSpacing(12);
    file_identity->addWidget(file_icon, 0, Qt::AlignTop);
    auto *file_identity_text = new QVBoxLayout;
    file_identity_text->addWidget(file_name);
    file_identity_text->addWidget(file_status);
    file_identity->addLayout(file_identity_text, 1);
    file_layout->addLayout(file_identity);
    auto *preview = new SearchPreview(*service, false, file_contents);
    file_layout->addWidget(preview);
    auto *file_open = button(QCoreApplication::translate("Fora.Deck", "Open"), "primary", "file");
    file_layout->addWidget(file_open);
    auto *similar = button(QCoreApplication::translate("Fora.Deck", "Find similar"), nullptr, "image");
    similar->setObjectName("similar_from_details");
    file_layout->addWidget(similar);
    QObject::connect(similar, &QPushButton::clicked, file_contents, [=] {
        if (service->selected_file_available())
            if (auto *view = file_contents->window()->findChild<SearchResults *>("file_list"))
                view->find_similar(service->selected_file());
    });
    const auto selected_file_field = [=](const QString &caption) {
        file_layout->addWidget(label(caption, "muted"));
        auto *value = label({});
        value->setAccessibleName(caption);
        value->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        value->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        value->setMinimumWidth(0);
        file_layout->addWidget(value);
        return value;
    };
    auto *file_type = selected_file_field(QCoreApplication::translate("Fora.Deck", "File type"));
    auto *file_size = selected_file_field(QCoreApplication::translate("Fora.Deck", "Size"));
    auto *file_modified = selected_file_field(QCoreApplication::translate("Fora.Deck", "Modified"));
    auto *file_tags = selected_file_field(QCoreApplication::translate("Fora.Deck", "Tags"));
    auto *file_path = selected_file_field(QCoreApplication::translate("Fora.Deck", "File path"));
    auto *file_tools = new QHBoxLayout;
    auto *file_copy = button(QCoreApplication::translate("Fora.Deck", "Copy path"), nullptr, "copy");
    auto *file_folder = button(QCoreApplication::translate("Fora.Deck", "Open folder"), nullptr, "folder");
    file_tools->addWidget(file_copy);
    file_tools->addWidget(file_folder);
    file_layout->addLayout(file_tools);
    file_layout->addSpacing(8);
    file_layout->addWidget(label(QCoreApplication::translate("Fora.Deck", "Opens with"), "muted"));
    auto *handler_row = new QHBoxLayout;
    auto *handler_icon = new QLabel;
    auto *handler_name = label({});
    handler_name->setObjectName("file_application_name");
    handler_name->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Opens with"));
    handler_row->addWidget(handler_icon, 0, Qt::AlignTop);
    handler_row->addWidget(handler_name, 1);
    file_layout->addLayout(handler_row);
    file_layout->addStretch();
    for (auto *text : {file_name, file_status, handler_name}) {
        text->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        text->setMinimumWidth(0);
    }
    pages->addWidget(file_contents);
    struct FileInspection : QFutureWatcher<DesktopService::file_details> {
        using QFutureWatcher::QFutureWatcher;
        bool current = false;
        bool pending = false;
    };
    auto *inspection = new FileInspection(file_contents);
    auto *association = new QFutureWatcher<desktop_platform::file_association>(file_contents);
    const auto show_association = [=](const desktop_platform::file_association &result) {
        handler_name->setText(result.name.isEmpty()
                                  ? QCoreApplication::translate("Fora.Deck", "Default application not found")
                                  : result.name);
        QIcon image;
        if (!result.icon.isNull())
            image = QIcon(QPixmap::fromImage(result.icon));
        else if (!result.icon_name.isEmpty())
            image =
                QFileInfo(result.icon_name).isAbsolute() ? QIcon(result.icon_name) : QIcon::fromTheme(result.icon_name);
        const auto size = appearance::scaled(service->settings, 24);
        handler_icon->setFixedSize(size, size);
        handler_icon->setPixmap(image.pixmap(size, size));
        handler_icon->setVisible(!result.name.isEmpty() && !image.isNull());
    };
    const auto load_association = [=] {
        const auto requested_path = handler_name->property("file_path").toString();
        if (association->isRunning() || requested_path.isEmpty())
            return;
        if (association->property("file_path").toString() == requested_path) {
            show_association(association->result());
            return;
        }
        association->setProperty("file_path", requested_path);
        association->setFuture(
            QtConcurrent::run([requested_path] { return desktop_platform::default_file_application(requested_path); }));
    };
    QObject::connect(association, &QFutureWatcher<desktop_platform::file_association>::finished, file_contents,
                     [=] { load_association(); });
    QObject::connect(file_open, &QPushButton::clicked, file_contents, [=] {
        const auto selected_path = service->selected_file();
        if (selected_path.isEmpty() || service->profile_busy() || service->restart_required())
            return;
        if (!service->selected_file_available() || !desktop_platform::open_url(QUrl::fromLocalFile(selected_path)))
            service->notify(QCoreApplication::translate("Fora.Deck", "Could not open the file."));
        else
            service->record_file_use(selected_path);
    });
    QObject::connect(file_copy, &QPushButton::clicked, file_contents,
                     [=] { QApplication::clipboard()->setText(QDir::toNativeSeparators(service->selected_file())); });
    QObject::connect(file_folder, &QPushButton::clicked, file_contents, [=] {
        const auto selected_path = service->selected_file();
        if (!selected_path.isEmpty() &&
            !desktop_platform::open_url(QUrl::fromLocalFile(QFileInfo(selected_path).absolutePath())))
            service->notify(QCoreApplication::translate("Fora.Deck", "Could not open the folder."));
    });
    auto *empty = new QWidget;
    auto *empty_layout = new QVBoxLayout(empty);
    empty_layout->setContentsMargins(20, 24, 20, 24);
    auto *empty_icon = new QLabel;
    empty_icon->setAlignment(Qt::AlignCenter);
    auto *empty_text = label(QCoreApplication::translate("Fora.Deck", "Select an application"));
    empty_text->setProperty("muted", true);
    empty_text->setAlignment(Qt::AlignCenter);
    empty_layout->addStretch();
    empty_layout->addWidget(empty_icon);
    empty_layout->addWidget(empty_text);
    empty_layout->addStretch();
    pages->addWidget(empty);
    auto update = [=] {
        const bool file_mode = service->file_search_active() || service->section() == "files";
        const auto selected_path = file_mode ? service->selected_file() : QString{};
        const auto *record = file_mode ? nullptr : service->selected();
        pages->setCurrentWidget(!selected_path.isEmpty() ? file_contents : record ? contents : empty);
        empty_text->setText(file_mode ? QCoreApplication::translate("Fora.Deck", "Select a file")
                                      : QCoreApplication::translate("Fora.Deck", "Select an application"));
        if (handler_name->property("file_path").toString() != selected_path) {
            handler_name->setProperty("file_path", selected_path);
            handler_name->setText(QCoreApplication::translate("Fora.Deck", "Detecting application…"));
            handler_icon->hide();
        }
        load_association();
        search_entry selection;
        if (service->file_search_active() && !selected_path.isEmpty()) {
            if (const auto *view = context.window->findChild<SearchResults *>("file_list"))
                selection = view->selected_file_entry();
            if (selection.path != selected_path)
                selection = {};
        }
        preview->set_entry(selection);
        if (!selected_path.isEmpty()) {
            const QFileInfo info(selected_path);
            // Coalesce rapid selection changes, and never wait for a worker or show a previous file's data.
            if (!inspection->pending && !inspection->current) {
                inspection->current = true;
                inspection->pending = true;
                inspection->setFuture(service->inspect_selected_file());
            }
            const bool ready = inspection->current && !inspection->pending;
            const auto details = ready ? inspection->result() : DesktopService::file_details{};
            const auto title = info.fileName();
            file_name->setAccessibleName(title);
            file_name->setToolTip(title);
            file_name->setText(file_name->fontMetrics().elidedText(title, Qt::ElideMiddle,
                                                                   appearance::scaled(service->settings, 340)));
            file_status->setText(!ready || details.available ? info.suffix().toUpper()
                                                             : QCoreApplication::translate("Fora.Deck", "Unavailable"));
            if (!service->file_match_detail().isEmpty() && selection.extension != "pdf")
                file_status->setText(
                    file_status->text() + " · " +
                    (selection.location_label.isEmpty() ? service->file_match_detail() : selection.location_label));
            file_type->setText(details.type);
            file_size->setText(details.available ? QLocale{}.formattedDataSize(details.size) : QString::fromUtf8("—"));
            file_modified->setText(details.available ? QLocale{}.toString(details.modified, QLocale::ShortFormat)
                                                     : QString::fromUtf8("—"));
            const auto selected_tags = service->files->tags_for(selected_path);
            file_tags->setText(selected_tags.isEmpty() ? QCoreApplication::translate("Fora.Deck", "No tags")
                                                       : '#' + selected_tags.join("   #"));
            file_path->setText(QDir::toNativeSeparators(selected_path));
            file_path->setToolTip(file_path->text());
            const auto size = appearance::scaled(service->settings, 56);
            file_icon->setFixedSize(size, size);
            const auto image = details.available
                                   ? service->model.file_icon(selected_path, details.modified.toMSecsSinceEpoch(),
                                                              details.size, selection.revision)
                                   : appearance::icon("file");
            file_icon->setPixmap(image.pixmap(size, size));
            file_icon->setVisible(selection.path.isEmpty() || !ContentWorker::supports_image(selection.extension));
            const bool enabled = !service->profile_busy() && !service->restart_required();
            file_open->setEnabled(enabled && details.available);
            similar->setVisible(enabled && details.available && service->files->content_available() &&
                                ContentWorker::supports_image(info.suffix().toLower()) &&
                                service->files->analysis_scope().features.photos &&
                                service->files->analysis_scope().allows(selected_path));
            file_copy->setEnabled(enabled);
            file_folder->setEnabled(enabled);
        }
        name->setText(record ? record->name : QCoreApplication::translate("Fora.Deck", "Select an application"));
        terminate->setVisible(record && record->running);
        show_usage(record, 0);
        status->setText(record ? record->running     ? QCoreApplication::translate("Fora.Deck", "● Running")
                                 : record->available ? QCoreApplication::translate("Fora.Deck", "Not running")
                                 : record->volume_unavailable
                                     ? QCoreApplication::translate("Fora.Deck", "Drive disconnected or unavailable")
                                     : QCoreApplication::translate("Fora.Deck", "File unavailable; the entry is kept")
                               : QCoreApplication::translate("Fora.Deck", "Details will appear here."));
        installed->setEnabled(management_available && record && !service->profile_busy() &&
                              !service->restart_required());
        launch_count->setText(QLocale{}.toString(record ? record->launch_count : qint64{0}));
        last_launch->setText(
            record && record->last_launch > 0
                ? QLocale{}.toString(QDateTime::fromSecsSinceEpoch(record->last_launch), QLocale::ShortFormat)
                : QCoreApplication::translate("Fora.Deck", "Never"));
        tags->setText(record && !record->tags.isEmpty() ? '#' + record->tags.join("   #")
                                                        : QCoreApplication::translate("Fora.Deck", "No tags"));
        aliases->setVisible(record && !record->aliases.isEmpty());
        if (record && !record->aliases.isEmpty())
            aliases->setText(
                QCoreApplication::translate("Fora.Deck", "Search aliases: %1").arg(record->aliases.join(", ")));
        const auto target_path = record ? Application::application_path(*record) : QString{};
        const bool local_path = record && (Application::file_target(*record) ||
                                           (Application::target_kind(*record) == "steam" && !target_path.isEmpty()));
        path_caption->setText(local_path ? QCoreApplication::translate("Fora.Deck", "Application path")
                                         : QCoreApplication::translate("Fora.Deck", "Launch target"));
        path->setAccessibleName(path_caption->text());
        const auto shown_path = !record ? QString{} : local_path ? QDir::toNativeSeparators(target_path) : record->path;
        path->set_target(shown_path, local_path);
        folder->setVisible(record && (Application::file_target(*record) || !record->installation_directory.isEmpty()));
        recover_path->setVisible(record && Application::file_target(*record) && !record->available);
        const QSignalBlocker profile_blocker(profiles);
        const auto selected_profile = record && profiles->property("application_id").toLongLong() == record->id
                                          ? profiles->currentData().toString()
                                      : record ? record->default_launch_profile
                                               : QString{};
        profiles->setProperty("application_id", record ? record->id : 0);
        profiles->clear();
        const auto browser_profiles = record ? service->launch_profiles(*record) : QVector<launch_profile>{};
        profile_actions->setVisible(!browser_profiles.isEmpty());
        profiles->addItem(QCoreApplication::translate("Fora.Deck", "Configured launch arguments"), QString{});
        for (const auto &profile : browser_profiles)
            profiles->addItem(profile.icon_path.isEmpty() ? appearance::icon(profile.kind == "private" ? "lock" : "app")
                                                          : QIcon(profile.icon_path),
                              profile.name, profile.id);
        if (!selected_profile.isEmpty() && profiles->findData(selected_profile) < 0)
            profiles->addItem(QCoreApplication::translate("Fora.Deck", "Unavailable profile: %1").arg(selected_profile),
                              selected_profile);
        profiles->setCurrentIndex(qMax(0, profiles->findData(selected_profile)));
        const bool can_change = record && !service->profile_busy() && !service->restart_required();
        launch_selected_profile->setEnabled(can_change && record->available);
        default_profile->setEnabled(can_change);
        recover_path->setEnabled(record && !service->profile_busy() && !service->restart_required() &&
                                 !service->is_discovering() && !service->is_scenario_active());
        arguments->setText(record && !record->arguments.isEmpty()
                               ? QCoreApplication::translate("Fora.Deck", "Arguments: ") + record->arguments
                               : QString{});
        arguments->setVisible(!arguments->text().isEmpty());
        copy_arguments->setVisible(!arguments->text().isEmpty());
        QIcon image = appearance::icon("app");
        if (record)
            for (int row = 0; row < service->model.rowCount(); ++row) {
                const auto index = service->model.index(row, 0);
                if (index.data(LibraryModel::id_role).toLongLong() == record->id) {
                    const auto cached = qvariant_cast<QIcon>(index.data(Qt::DecorationRole));
                    if (!cached.isNull())
                        image = cached;
                    break;
                }
            }
        const auto icon_size = appearance::scaled(service->settings, 56);
        icon->setFixedSize(icon_size, icon_size);
        icon->setPixmap(image.pixmap(icon_size, icon_size));
        const auto empty_icon_size = appearance::scaled(service->settings, 24);
        empty_icon->setPixmap(appearance::icon(file_mode ? "file" : "app").pixmap(empty_icon_size, empty_icon_size));
        status->setProperty("status_kind", record && record->running      ? "running"
                                           : record && !record->available ? "warning"
                                                                          : "neutral");
        status->style()->unpolish(status);
        status->style()->polish(status);
    };
    QObject::connect(service, &DesktopService::launch_profiles_changed, contents, [=](const QString &changed_path) {
        if (const auto *record = service->selected(); record && record->path == changed_path)
            update();
    });
    QObject::connect(service, &DesktopService::selection_changed, contents, update);
    const auto refresh_file = [=] {
        inspection->current = false;
        update();
    };
    QObject::connect(inspection, &FileInspection::finished, file_contents, [=] {
        inspection->pending = false;
        update();
    });
    QObject::connect(service, &DesktopService::file_selection_changed, contents, refresh_file);
    // Two queries can select the same path and excerpt with different highlighted terms.
    if (const auto *view = context.window->findChild<SearchResults *>("file_list"))
        QObject::connect(view, &SearchResults::height_changed, preview, [=] {
            if (service->file_search_active()) {
                const auto selection = view->selected_file_entry();
                preview->set_entry(selection.path == service->selected_file() ? selection : search_entry{});
            }
        });
    QObject::connect(service->files, &FileManager::index_refreshed, contents, refresh_file);
    QObject::connect(service->files, &FileManager::metadata_changed, contents, update);
    QObject::connect(&service->model, &LibraryModel::icon_ready, contents, update);
    QObject::connect(service, &DesktopService::appearance_changed, contents, update, Qt::QueuedConnection);
    QObject::connect(service, &DesktopService::navigation_changed, contents, update);
    QObject::connect(service, &DesktopService::profile_state_changed, contents, update);
    QObject::connect(service, &DesktopService::discovery_changed, contents, update);
    QObject::connect(service, &DesktopService::scenario_changed, contents, [=] { update(); });
    QObject::connect(&service->model, &QAbstractItemModel::dataChanged, contents, [=] { update(); });
    update();
    auto *result = scroll(container);
    result->viewport()->setAutoFillBackground(false);
    container->setAutoFillBackground(false);
    result->setObjectName("details");
    result->setParent(parent);
    result->setProperty("panel", true);
    apply_plugin_region(service, "details", result);
    apply_plugin_region(service, "details", contents,
                        {{"identity", identity},
                         {"actions", identity_tools},
                         {"metadata", root->itemAt(root->indexOf(process_usage))}});
    apply_plugin_region(service, "details", file_contents,
                        {{"identity", file_identity}, {"actions", file_tools}, {"metadata", handler_row}});
    return result;
}

QWidget *application_menu(const ui_context &context, QWidget *const parent) {
    auto *menu = new QMenu(parent);
    for (const auto &id : {"launch", "new_instance", "terminate", "open_folder", "copy_path", "copy_arguments"})
        menu->addAction(context.actions.value(id));
    auto *service = static_cast<DesktopService *>(context.service);
    const auto ids = service->selections();
    const auto selected = service->selection();
    const auto close_if_selection_changed = [menu, service, ids, selected] {
        // Shared actions use the current selection, not the row that opened this menu.
        if (service->selection() != selected || service->selections() != ids)
            menu->close();
    };
    QObject::connect(service, &DesktopService::selection_changed, menu, close_if_selection_changed);
    QObject::connect(service, &DesktopService::selections_changed, menu, close_if_selection_changed);
    if (ids.size() > 1) {
        auto *favorites =
            menu->addMenu(appearance::icon("favorite"), QCoreApplication::translate("Fora.Deck", "Favorites"));
        favorites->setEnabled(context.actions.value("favorite")->isEnabled());
        auto *add = favorites->addAction(QCoreApplication::translate("Fora.Deck", "Add to favorites"));
        auto *remove = favorites->addAction(QCoreApplication::translate("Fora.Deck", "Remove from favorites"));
        QObject::connect(add, &QAction::triggered, favorites, [=] { service->update_metadata(ids, {}, {}, 1); });
        QObject::connect(remove, &QAction::triggered, favorites, [=] { service->update_metadata(ids, {}, {}, 0); });
    } else {
        menu->addAction(context.actions.value("favorite"));
    }
    for (const auto &id : {"edit_application", "bulk_edit", "undo_removal"})
        menu->addAction(context.actions.value(id));
    if (const auto *record = service->selected()) {
        const auto profiles = service->launch_profiles(*record);
        if (!profiles.isEmpty()) {
            auto *launch_profiles = menu->addMenu(QCoreApplication::translate("Fora.Deck", "Browser launch profiles"));
            auto *defaults =
                launch_profiles->addMenu(QCoreApplication::translate("Fora.Deck", "Default launch profile"));
            const auto application_id = record->id;
            auto *configured =
                defaults->addAction(QCoreApplication::translate("Fora.Deck", "Configured launch arguments"));
            configured->setCheckable(true);
            configured->setChecked(record->default_launch_profile.isEmpty());
            QObject::connect(configured, &QAction::triggered, menu,
                             [=] { service->set_application_default_profile(application_id, {}); });
            for (const auto &profile : profiles) {
                const auto icon = profile.icon_path.isEmpty()
                                      ? appearance::icon(profile.kind == "private" ? "lock" : "app")
                                      : QIcon(profile.icon_path);
                auto *launch = launch_profiles->addAction(icon, profile.name);
                launch->setEnabled(record->available && !service->profile_busy() && !service->restart_required());
                QObject::connect(launch, &QAction::triggered, menu,
                                 [=] { service->request_launch_profile(application_id, profile.id); });
                auto *set_default = defaults->addAction(icon, profile.name);
                set_default->setCheckable(true);
                set_default->setChecked(record->default_launch_profile == profile.id);
                QObject::connect(set_default, &QAction::triggered, menu,
                                 [=] { service->set_application_default_profile(application_id, profile.id); });
            }
            defaults->setEnabled(!service->profile_busy() && !service->restart_required());
        }
    }
    if (const auto *record = service->selected(); record && Application::file_target(*record) && !record->available) {
        auto *recover = menu->addAction(QCoreApplication::translate("Fora.Deck", "Locate application…"));
        recover->setEnabled(!service->profile_busy() && !service->restart_required() && !service->is_discovering() &&
                            !service->is_scenario_active());
        const auto original = *record;
        QObject::connect(recover, &QAction::triggered, menu,
                         [=] { select_application_replacement(service, original, parent); });
    }
    menu->addSeparator();
    menu->addAction(context.actions.value("remove_application"));
    return menu;
}

// Keep application IDs, not the temporary fallback icons returned while the library is loading.
class ScenarioListItem final : public QListWidgetItem {
    const LibraryModel &library;
    const int icon_size;
    QVector<qint64> applications;

public:
    ScenarioListItem(const LibraryModel &model, const scenario_record &record, int size)
        : QListWidgetItem(record.name +
                          QCoreApplication::translate("Fora.Deck", "\nApplications: %1").arg(record.steps.size())),
          library(model), icon_size(size) {
        for (const auto &step : record.steps) {
            if (library.row_for_id(step.application_id) >= 0)
                applications.append(step.application_id);
            if (applications.size() == 3)
                break;
        }
    }

    QVariant data(int role) const override {
        if (role != Qt::DecorationRole)
            return QListWidgetItem::data(role);
        if (applications.isEmpty())
            return appearance::icon("scenarios");
        QPixmap preview(icon_size * 3, icon_size);
        preview.fill(Qt::transparent);
        QPainter painter(&preview);
        int offset = 0;
        for (const auto id : applications) {
            const auto index = library.index(library.row_for_id(id), 0);
            const auto image = qvariant_cast<QIcon>(index.data(Qt::DecorationRole));
            image.paint(&painter, offset, 0, icon_size, icon_size);
            offset += icon_size;
        }
        painter.end();
        return QIcon(preview);
    }
};

class ScenarioStepItem final : public QTreeWidgetItem {
    const LibraryModel &library;
    const qint64 application_id;

public:
    ScenarioStepItem(const LibraryModel &model, qint64 id, const QStringList &labels)
        : QTreeWidgetItem(labels), library(model), application_id(id) {}

    QVariant data(int column, int role) const override {
        if (column != 0 || role != Qt::DecorationRole)
            return QTreeWidgetItem::data(column, role);
        const auto row = library.row_for_id(application_id);
        if (row < 0)
            return appearance::icon("app");
        return library.index(row, 0).data(Qt::DecorationRole);
    }
};

QWidget *scenarios(const ui_context &context, QWidget *const parent) {
    auto *service = static_cast<DesktopService *>(context.service);
    class ScenarioWorkspace final : public QWidget {
    public:
        QBoxLayout *columns = nullptr;
        int stack_width = 0;
        bool removing = false;
        using QWidget::QWidget;

    protected:
        void resizeEvent(QResizeEvent *event) override {
            QWidget::resizeEvent(event);
            if (columns)
                columns->setDirection(width() < stack_width ? QBoxLayout::TopToBottom : QBoxLayout::LeftToRight);
        }
    };
    auto *widget = new ScenarioWorkspace(parent);
    widget->stack_width = appearance::scaled(*context.settings, 720);
    auto *root = new QVBoxLayout(widget);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(16);
    auto *header = new AdaptiveToolbar;
    header->addWidget(label(QCoreApplication::translate("Fora.Deck", "Scenarios"), "heading"), 1);
    header->addWidget(action_button(context.actions.value("add_scenario")));
    root->addLayout(header);
    auto *columns = new QBoxLayout(QBoxLayout::LeftToRight);
    columns->setSpacing(20);
    widget->columns = columns;
    root->addLayout(columns, 1);
    auto *master = new QWidget;
    auto *master_layout = new QVBoxLayout(master);
    master_layout->setContentsMargins(0, 0, 0, 0);
    columns->addWidget(master, 2);
    auto *list = new QListWidget;
    list->setSpacing(4);
    list->setMinimumWidth(0);
    list->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Scenarios"));
    master_layout->addWidget(list, 1);
    auto *empty = label(
        QCoreApplication::translate("Fora.Deck", "Create a scenario to open several applications in order."), "muted");
    master_layout->addWidget(empty);
    auto *detail = new QWidget;
    detail->setMinimumWidth(0);
    auto *detail_layout = new QVBoxLayout(detail);
    detail_layout->setContentsMargins(0, 0, 0, 0);
    detail_layout->setSpacing(12);
    columns->addWidget(detail, 3);
    auto *title = label(QCoreApplication::translate("Fora.Deck", "Select a scenario"), "subheading");
    detail_layout->addWidget(title);
    auto *status = label("", "muted");
    detail_layout->addWidget(status);
    auto *steps = new QTreeWidget;
    steps->setRootIsDecorated(false);
    steps->setHeaderLabels({QCoreApplication::translate("Fora.Deck", "Application"),
                            QCoreApplication::translate("Fora.Deck", "Step status")});
    steps->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    steps->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    steps->setSelectionMode(QAbstractItemView::NoSelection);
    steps->setWordWrap(true);
    steps->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Scenario steps"));
    class StepDelegate final : public QStyledItemDelegate {
    public:
        using QStyledItemDelegate::QStyledItemDelegate;
        void paint(QPainter *painter, const QStyleOptionViewItem &option, const QModelIndex &index) const override {
            if (index.column() != 0) {
                QStyledItemDelegate::paint(painter, option, index);
                return;
            }
            auto content = option;
            const int gutter = qMax(16, option.fontMetrics.height());
            content.rect.adjust(gutter, 0, 0, 0);
            QStyledItemDelegate::paint(painter, content, index);
            painter->save();
            const int center_x = option.rect.left() + gutter / 2;
            const int center_y = option.rect.center().y();
            painter->setPen(option.palette.color(QPalette::Mid));
            if (index.row() > 0)
                painter->drawLine(center_x, option.rect.top(), center_x, center_y);
            if (index.row() + 1 < index.model()->rowCount(index.parent()))
                painter->drawLine(center_x, center_y, center_x, option.rect.bottom());
            painter->setBrush(option.palette.color(QPalette::Window));
            painter->drawEllipse(QPoint(center_x, center_y), 3, 3);
            painter->restore();
        }
    };
    steps->setItemDelegate(new StepDelegate(steps));
    detail_layout->addWidget(steps, 1);
    QObject::connect(&service->model, &QAbstractItemModel::dataChanged, widget,
                     [list, steps](const QModelIndex &, const QModelIndex &, const QList<int> &roles) {
                         if (roles.contains(Qt::DecorationRole)) {
                             list->viewport()->update();
                             steps->viewport()->update();
                         }
                     });
    const auto selection = [list] { return list->selectionModel()->selectedIndexes().value(0); };
    const auto rebuild_steps = [=] {
        steps->clear();
        const auto selected = selection();
        if (!selected.isValid()) {
            title->setText(QCoreApplication::translate("Fora.Deck", "Select a scenario"));
            status->hide();
            return;
        }
        const auto id = selected.data(Qt::UserRole).toLongLong();
        title->setText(selected.data(Qt::UserRole + 1).toString());
        QVector<scenario_step> records;
        const bool has_run = id == service->scenario_run_id();
        status->setVisible(has_run && !status->text().isEmpty());
        if (has_run)
            records = service->scenario_run_steps();
        else
            for (const auto &record : service->catalog().scenarios)
                if (record.id == id) {
                    records = record.steps;
                    break;
                }
        for (qsizetype index = 0; index < records.size(); ++index) {
            const auto &step = records[index];
            const auto *app = service->model.find(step.application_id);
            const auto name = app ? app->name : QCoreApplication::translate("Fora.Deck", "Missing application");
            const auto state = has_run        ? service->scenario_step_status(index)
                               : step.enabled ? QCoreApplication::translate("Fora.Deck", "Waiting")
                                              : QCoreApplication::translate("Fora.Deck", "Skipped");
            QStringList information;
            if (step.delay_ms > 0)
                information << QCoreApplication::translate("Fora.Deck", "Delay: %1 s").arg(step.delay_ms / 1000.0);
            if (!step.launch_profile.isEmpty()) {
                QString profile_name = step.launch_profile;
                if (app)
                    for (const auto &profile : service->launch_profiles(*app))
                        if (profile.id == step.launch_profile) {
                            profile_name = profile.name;
                            break;
                        }
                information << QCoreApplication::translate("Fora.Deck", "Profile: %1").arg(profile_name);
            }
            const auto description = QString::number(index + 1) + ". " + name +
                                     (information.isEmpty() ? QString{} : "\n" + information.join(" · "));
            auto *item = new ScenarioStepItem(service->model, step.application_id, {description, state});
            steps->addTopLevelItem(item);
            const bool current_step = has_run && service->is_scenario_active() &&
                                      (state == QCoreApplication::translate("Fora.Deck", "Delay") ||
                                       state == QCoreApplication::translate("Fora.Deck", "Launching"));
            if (current_step)
                for (int column = 0; column < 2; ++column) {
                    item->setBackground(column, steps->palette().highlight());
                    item->setForeground(column, steps->palette().highlightedText());
                }
            item->setSizeHint(0, {0, appearance::scaled(service->settings, information.isEmpty() ? 52 : 72)});
            item->setToolTip(0, description);
            item->setToolTip(1, state);
        }
    };
    QObject::connect(service, &DesktopService::scenario_steps_changed, widget, rebuild_steps);
    QObject::connect(service, &DesktopService::catalog_changed, widget, rebuild_steps);
    QObject::connect(list, &QListWidget::itemSelectionChanged, widget, rebuild_steps);
    auto *tools = new AdaptiveToolbar;
    auto *run = button(QCoreApplication::translate("Fora.Deck", "Run scenario"), "primary", "play");
    auto *edit = button(QCoreApplication::translate("Fora.Deck", "Edit"), nullptr, "edit");
    auto *remove = button(QCoreApplication::translate("Fora.Deck", "Remove"), "danger", "trash");
    auto *stop = button(QCoreApplication::translate("Fora.Deck", "Stop"), nullptr, "stop");
    stop->setToolTip(QCoreApplication::translate(
        "Fora.Deck", "The scenario stopped. Applications already opened will keep running."));
    remove->setProperty("quiet", true);
    auto *issues = new QPlainTextEdit;
    issues->setReadOnly(true);
    issues->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Scenario issues"));
    auto *recheck = button(QCoreApplication::translate("Fora.Deck", "Check again"), nullptr, "refresh");
    detail_layout->addWidget(issues);
    const auto check_selected = [=] {
        const auto id = selection().data(Qt::UserRole).toLongLong();
        edit->setEnabled(id != 0);
        remove->setEnabled(id && !widget->removing);
        const bool can_check = id && !service->is_scenario_active() && !service->profile_busy() &&
                               !service->restart_required() && service->section() == "scenarios";
        if (can_check)
            service->check_scenario(id);
        const bool checked = service->scenario_checked(id);
        const auto problems = service->scenario_issues(id);
        issues->setPlainText(!checked ? QCoreApplication::translate("Fora.Deck", "Checking scenario…")
                             : problems.isEmpty()
                                 ? QString{}
                                 : QCoreApplication::translate("Fora.Deck", "Fix the scenario before running it:") +
                                       "\n" + problems.join('\n'));
        issues->setVisible(can_check && (!checked || !problems.isEmpty()));
        run->setEnabled(can_check && checked && problems.isEmpty());
        recheck->setEnabled(can_check && checked);
    };
    QObject::connect(list, &QListWidget::itemSelectionChanged, widget, check_selected);
    QObject::connect(service, &DesktopService::navigation_changed, widget, check_selected);
    QObject::connect(service, &DesktopService::profile_state_changed, widget, check_selected);
    QObject::connect(service, &DesktopService::scenario_check_changed, widget, [=](const qint64 id) {
        if (!id || selection().data(Qt::UserRole).toLongLong() == id)
            check_selected();
    });
    QObject::connect(recheck, &QPushButton::clicked, widget, [=] {
        if (const auto id = selection().data(Qt::UserRole).toLongLong())
            service->check_scenario(id, true);
        check_selected();
    });
    tools->addWidget(run);
    tools->addWidget(stop);
    detail_layout->insertLayout(1, tools);
    auto *secondary_tools = new AdaptiveToolbar;
    secondary_tools->addWidget(edit);
    secondary_tools->addWidget(remove);
    secondary_tools->addWidget(recheck);
    detail_layout->addLayout(secondary_tools);
    auto rebuild = [=] {
        widget->stack_width = appearance::scaled(service->settings, 720);
        list->setMinimumHeight(appearance::scaled(service->settings, 84));
        steps->setMinimumHeight(appearance::scaled(service->settings, 150));
        issues->setMinimumHeight(appearance::scaled(service->settings, 60));
        issues->setMaximumHeight(appearance::scaled(service->settings, 150));
        columns->setDirection(widget->width() < widget->stack_width ? QBoxLayout::TopToBottom
                                                                    : QBoxLayout::LeftToRight);
        const auto selected = selection().data(Qt::UserRole).toLongLong();
        list->clear();
        for (const auto &record : service->catalog().scenarios) {
            auto *item = new ScenarioListItem(service->model, record, appearance::scaled(service->settings, 20));
            list->addItem(item);
            item->setData(Qt::UserRole, record.id);
            item->setData(Qt::UserRole + 1, record.name);
            item->setSizeHint({100, appearance::scaled(service->settings, 64)});
            if (record.id == selected)
                list->setCurrentItem(item);
        }
        list->setIconSize({appearance::scaled(service->settings, 60), appearance::scaled(service->settings, 20)});
        if (!list->currentItem() && list->count())
            list->setCurrentRow(0);
        const bool has = list->count() > 0;
        empty->setVisible(!has);
        detail->setVisible(has);
        stop->setEnabled(service->is_scenario_active());
        check_selected();
        rebuild_steps();
    };
    auto run_selected = [=] {
        if (const auto id = selection().data(Qt::UserRole).toLongLong())
            service->run_scenario(id);
    };
    QObject::connect(run, &QPushButton::clicked, widget, run_selected);
    QObject::connect(list, &QListWidget::itemDoubleClicked, widget, [=] { run_selected(); });
    QObject::connect(edit, &QPushButton::clicked, widget, [=] {
        const auto id = selection().data(Qt::UserRole).toLongLong();
        if (!id)
            return;
        for (const auto &record : service->catalog().scenarios)
            if (record.id == id) {
                auto edit_context = context;
                edit_context.parameters.insert("scenario", QVariant::fromValue(record));
                open_dialog("scenario_editor", edit_context);
                break;
            }
    });
    QObject::connect(service, &DesktopService::operation_changed, remove, [=](const operation_result &result) {
        if (result.operation == "remove_scenario") {
            widget->removing = result.state == operation_state::loading;
            remove->setEnabled(!widget->removing && selection().isValid());
        }
    });
    QObject::connect(remove, &QPushButton::clicked, widget, [=] {
        const auto selected = selection();
        const auto id = selected.data(Qt::UserRole).toLongLong();
        const auto name = selected.data(Qt::UserRole + 1).toString();
        if (!id || !confirm(widget, QCoreApplication::translate("Fora.Deck", "Remove scenario"),
                            QCoreApplication::translate("Fora.Deck", "Remove scenario “%1”?").arg(name)))
            return;
        // The confirmation dialog can process a catalog refresh and select a different row.
        const auto current = selection();
        if (remove->isEnabled() && current.data(Qt::UserRole).toLongLong() == id &&
            current.data(Qt::UserRole + 1).toString() == name)
            service->remove_scenario(id);
    });
    QObject::connect(stop, &QPushButton::clicked, service, &DesktopService::cancel_scenario);
    QObject::connect(service, &DesktopService::catalog_changed, widget, rebuild);
    QObject::connect(service, &DesktopService::appearance_changed, widget, rebuild, Qt::QueuedConnection);
    QObject::connect(service, &DesktopService::scenario_changed, widget, [=](const QString &text) {
        status->setText(text);
        const auto id = selection().data(Qt::UserRole).toLongLong();
        status->setVisible(id && id == service->scenario_run_id());
        stop->setEnabled(service->is_scenario_active());
        check_selected();
    });
    rebuild();
    apply_plugin_region(
        service, "scenarios", widget,
        {{"list", columns->itemAt(columns->indexOf(master))}, {"detail", columns->itemAt(columns->indexOf(detail))}},
        columns);
    return scrollable_results(widget, list);
}
}

void register_library_views(UiRegistry &registry) {
    registry.add_default("discovery_progress", discovery_status);
    registry.add_default("navigation", navigation);
    registry.add_default("search_bar", search_bar);
    registry.add_default("my_files", my_files);
    registry.add_default("file_workspace", file_workspace);
    registry.add_default("library", library);
    registry.add_default("details", details);
    registry.add_default("details_dialog", [](const ui_context &context, QWidget *const parent) {
        auto *dialog = new QDialog(parent);
        const auto *service = static_cast<DesktopService *>(context.service);
        dialog->setWindowTitle(QCoreApplication::translate(
            "Fora.Deck",
            service->file_search_active() || service->section() == "files" ? "File details" : "Application details"));
        prepare_dialog(dialog, context, {400, 660}, {300, 320});
        auto *layout = new QVBoxLayout(dialog);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(context.registry->create("details", context, dialog), 1);
        auto *close = button(QCoreApplication::translate("Fora.Deck", "Close"));
        layout->addWidget(close);
        QObject::connect(close, &QPushButton::clicked, dialog, &QDialog::accept);
        return dialog;
    });
    registry.add_default("scenarios", scenarios);
    registry.add_default("workspaces", workspaces_view);
    registry.add_default("application_menu", application_menu);
}

#include "LibraryViews.moc"
