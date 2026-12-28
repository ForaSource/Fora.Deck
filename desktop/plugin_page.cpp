#include <algorithm>
#include <QApplication>
#include <QBoxLayout>
#include <QLabel>
#include <QPainter>
#include <QPushButton>

#include "appearance.h"
#include "plugin_page.h"
#include "PluginApi.h"
#include "PluginPresentation.h"

namespace {
int scaled(int pixels) {
    return qRound(pixels * std::max(14, qApp->font().pixelSize()) / 14.0);
}

// A single long token must wrap inside the details pane, including at a large text scale.
class PanelLabel final : public QLabel {
    static constexpr int wrap = Qt::TextWordWrap | Qt::TextWrapAnywhere;

public:
    using QLabel::QLabel;

    int heightForWidth(int width) const override {
        return std::max(
            QLabel::heightForWidth(width),
            fontMetrics().boundingRect(QRect(0, 0, std::max(1, width), QWIDGETSIZE_MAX), wrap, text()).height());
    }

protected:
    void paintEvent(QPaintEvent *event) override {
        if (minimumSizeHint().width() <= width()) {
            QLabel::paintEvent(event);
            return;
        }
        QPainter painter(this);
        painter.setPen(palette().color(foregroundRole()));
        painter.drawText(contentsRect(), wrap | alignment(), text());
    }
};

// The scroll area needs the height for the proposed width before any widgets are resized.
// Keep the same instances and focus chain as rows wrap or unwrap.
class PageGrid final : public QLayout {
    QList<QLayoutItem *> cells;
    const int columns;
    const int minimum_width;

    int arrange(QRect area, bool apply) const {
        const int gap = spacing();
        const int count = this->count();
        const int width = std::max(1, area.width());
        const int tracks = std::max(1, std::min({columns, count, (width + gap) / (minimum_width + gap)}));
        const int pitch = width + gap;
        int height = 0;
        for (int first = 0; first < count; first += tracks) {
            const int length = std::min(tracks, count - first);
            int row_height = 0;
            const auto left = [&](int column) { return column * pitch / tracks; };
            const auto span = [&](int column) { return left(column + 1) - left(column) - gap; };
            for (int column = 0; column < length; ++column) {
                auto *cell = cells.at(first + column);
                const int needed =
                    cell->hasHeightForWidth() ? cell->heightForWidth(span(column)) : cell->sizeHint().height();
                row_height = std::max({row_height, needed, cell->minimumSize().height()});
            }
            if (first)
                height += gap;
            if (apply)
                for (int column = 0; column < length; ++column)
                    cells.at(first + column)
                        ->setGeometry(QRect(area.x() + left(column), area.y() + height, span(column), row_height));
            height += row_height;
        }
        return height;
    }

public:
    explicit PageGrid(const QJsonObject &layout)
        : columns(layout.value("columns").toInt(3)), minimum_width(scaled(layout.value("minColumnWidth").toInt(260))) {
        setContentsMargins(0, 0, 0, 0);
        setSpacing(scaled(layout.value("gap").toInt(16)));
    }
    ~PageGrid() override { qDeleteAll(cells); }
    int count() const override { return static_cast<int>(cells.size()); }
    void addItem(QLayoutItem *item) override {
        cells.append(item);
        invalidate();
    }
    QLayoutItem *itemAt(int index) const override { return cells.value(index); }
    QLayoutItem *takeAt(int index) override {
        if (index < 0 || index >= count())
            return nullptr;
        invalidate();
        return cells.takeAt(index);
    }
    bool hasHeightForWidth() const override { return true; }
    Qt::Orientations expandingDirections() const override { return Qt::Horizontal; }
    int heightForWidth(int width) const override { return arrange(QRect(0, 0, width, 0), false); }
    QSize sizeHint() const override {
        const int width = columns * (minimum_width + spacing()) - spacing();
        return {width, heightForWidth(width)};
    }
    QSize minimumSize() const override { return {0, sizeHint().height()}; }
    void setGeometry(const QRect &area) override {
        QLayout::setGeometry(area);
        arrange(area, true);
    }
};

enum class mark_shape { tile, pill, caption };

// These marks use the active surface's palette, including when a theme changes while a page is open.
class PageMark final : public QLabel {
    const QString tone;
    const QString symbol;
    const mark_shape shape;

    int symbol_width() const { return shape == mark_shape::pill && !symbol.isEmpty() ? scaled(23) : 0; }

    QColor ink(const QJsonObject &colors, const QColor &surface, const QColor &text, int fill_alpha) const {
        const bool dark = foradeck::plugin_api::luminance(surface) < 0.4;
        QColor color(colors.value("accent").toString());
        if (tone == "neutral")
            return text;
        if (tone.startsWith('#'))
            color = QColor(tone);
        else if (tone == "success")
            color = QColor(dark ? "#87DFBB" : "#126648");
        else if (tone == "warning")
            color = QColor(dark ? "#F5CA85" : "#844D0C");
        else if (!color.isValid())
            color = qApp->palette().color(QPalette::Link);
        const auto contrast = [&] {
            const auto alpha = fill_alpha / 255.0f;
            const auto backdrop = QColor::fromRgbF(surface.redF() * (1 - alpha) + color.redF() * alpha,
                                                   surface.greenF() * (1 - alpha) + color.greenF() * alpha,
                                                   surface.blueF() * (1 - alpha) + color.blueF() * alpha);
            return foradeck::plugin_api::contrast(backdrop, color);
        };
        // Blend weak accents toward the theme text instead of losing the hue on light surfaces.
        for (int step = 0; step < 8 && contrast() < 5.5; ++step)
            color = QColor::fromRgbF((3 * color.redF() + text.redF()) / 4, (3 * color.greenF() + text.greenF()) / 4,
                                     (3 * color.blueF() + text.blueF()) / 4);
        return fill_alpha && contrast() < 3.0 ? text : color;
    }

public:
    PageMark(const QString &tone, const QString &symbol, mark_shape shape, QWidget *parent)
        : QLabel(parent), tone(tone), symbol(symbol), shape(shape) {
        setProperty("plugin_painted_control", true);
        setTextFormat(Qt::PlainText);
        setSizePolicy(shape == mark_shape::tile ? QSizePolicy::Fixed : QSizePolicy::Maximum, QSizePolicy::Fixed);
    }
    QSize sizeHint() const override {
        auto font = this->font();
        font.setWeight(QFont::DemiBold);
        const QFontMetrics metrics(font);
        if (shape == mark_shape::tile) {
            const int side = std::max(scaled(38), metrics.height() + 10);
            return {side, side};
        }
        const auto padding = shape == mark_shape::caption ? 4 : scaled(22) + symbol_width();
        return {metrics.horizontalAdvance(text()) + padding, metrics.height() + scaled(10)};
    }
    QSize minimumSizeHint() const override {
        const auto hint = sizeHint();
        if (shape == mark_shape::tile)
            return hint;
        return {std::min(hint.width(), scaled(shape == mark_shape::caption ? 22 : 42)), hint.height()};
    }

protected:
    void paintEvent(QPaintEvent *) override {
        if (shape == mark_shape::caption) {
            QPainter painter(this);
            painter.setPen(palette().color(foregroundRole()));
            painter.drawText(rect(), Qt::AlignRight | Qt::AlignVCenter,
                             fontMetrics().elidedText(text(), Qt::ElideRight, width()));
            return;
        }
        const auto colors = PluginPresentation::widget_palette(*this);
        // A transparent label's Base role can be transparent black even on a white page.
        const bool notice = parentWidget()->objectName() == "plugin_notice";
        const QColor surface(
            colors.value(notice ? "background" : "surface").toString(qApp->palette().color(QPalette::Base).name()));
        const QColor text_color(colors.value("text").toString(qApp->palette().color(QPalette::Text).name()));
        const int fill_alpha = tone == "neutral" ? 18 : 32;
        const auto color = ink(colors, surface, text_color, notice ? fill_alpha : 0);
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        QColor fill = color;
        fill.setAlpha(fill_alpha);
        painter.setBrush(fill);
        painter.setPen(Qt::NoPen);
        const auto radius = scaled(shape == mark_shape::tile ? 10 : 7);
        painter.drawRoundedRect(rect(), radius, radius);
        const int inset = symbol_width();
        if (!symbol.isEmpty()) {
            const int side = height() * 3 / 5;
            const int x = inset ? scaled(9) : (width() - side) / 2;
            const auto bounds = QRect(x, (height() - side) / 2, side, side);
            appearance::icon(symbol, color, appearance::icon_state::item_selected).paint(&painter, bounds);
            if (!inset)
                return;
        }
        painter.setPen(color);
        QFont font = this->font();
        font.setWeight(QFont::DemiBold);
        painter.setFont(font);
        const auto caption = painter.fontMetrics().elidedText(text(), Qt::ElideRight, std::max(0, width() - inset - 6));
        painter.drawText(rect().adjusted(inset, 0, 0, 0), Qt::AlignCenter, caption);
    }
};
}

namespace plugin_page {
QLabel *label(const QString &text, QWidget *parent) {
    auto *result = new PanelLabel(parent);
    result->setTextFormat(Qt::PlainText);
    result->setTextInteractionFlags(Qt::NoTextInteraction);
    result->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    result->setWordWrap(true);
    result->setText(text);
    return result;
}

QLayout *grid(const QJsonObject &layout) {
    return new PageGrid(layout);
}

QVBoxLayout *body(QWidget *page, const QString &owner, const QJsonObject &description, const QImage &icon) {
    const auto layout = description.value("layout").toObject();
    auto *outer = new QHBoxLayout(page);
    outer->setContentsMargins(0, 0, 0, 0);
    auto *content = new QWidget(page);
    content->setObjectName("plugin_page_body");
    if (layout.contains("maxWidth"))
        content->setMaximumWidth(scaled(layout.value("maxWidth").toInt()));
    outer->addWidget(content);
    auto *body = new QVBoxLayout(content);
    const int padding = scaled(layout.value("padding").toInt(12));
    body->setContentsMargins(padding, padding, padding, padding);
    body->setSpacing(scaled(layout.value("gap").toInt(16)));
    auto *header = new QHBoxLayout;
    header->setSpacing(scaled(14));
    auto *mark = new QLabel(content);
    mark->setObjectName("plugin_page_icon");
    mark->setFixedSize(scaled(46), scaled(46));
    mark->setAlignment(Qt::AlignCenter);
    mark->setVisible(!icon.isNull());
    if (!icon.isNull())
        mark->setPixmap(QIcon(QPixmap::fromImage(icon)).pixmap(mark->size(), mark->devicePixelRatioF()));
    header->addWidget(mark, 0, Qt::AlignTop);
    auto *names = new QVBoxLayout;
    names->setSpacing(scaled(4));
    auto *title = label(description.value("title").toString(), content);
    title->setProperty("heading", true);
    title->setToolTip(owner.toHtmlEscaped());
    names->addWidget(title);
    auto *subtitle = label(description.value("subtitle").toString(owner), content);
    subtitle->setProperty("muted", true);
    names->addWidget(subtitle);
    header->addLayout(names, 3);
    if (description.contains("badge")) {
        auto *badge = new PageMark("accent", {}, mark_shape::pill, content);
        badge->setText(description.value("badge").toString());
        badge->setToolTip(badge->text().toHtmlEscaped());
        header->addWidget(badge, 2, Qt::AlignTop);
    }
    body->addLayout(header);
    return body;
}

void style_button(QPushButton *button, const QJsonObject &element) {
    const auto variant = element.value("variant").toString();
    if (variant == "primary")
        button->setProperty("primary", true);
    if (variant == "quiet")
        button->setProperty("quiet", true);
    if (variant == "danger")
        button->setProperty("danger", true);
    const auto icon = element.value("icon").toString();
    if (!icon.isEmpty()) {
        button->setProperty("appearance_icon", icon);
        button->setIconSize(QSize(scaled(18), scaled(18)));
        button->setIcon(appearance::icon(icon, variant == "primary" ? QColor("#181A1D")
                                                                    : button->palette().color(QPalette::ButtonText)));
    }
    button->setCursor(Qt::PointingHandCursor);
}

PageBlock::PageBlock(const QJsonObject &element, QPushButton *action, QWidget *parent)
    : QFrame(parent), action(action) {
    const auto type = element.value("type").toString();
    const bool notice = type == "notice";
    const bool stat = type == "stat";
    const auto tone = element.value("tone").toString(notice ? "neutral" : "accent");
    const auto symbol = element.value("icon").toString(notice ? "info" : QString{});
    setObjectName("plugin_" + type);
    setProperty("card", true);
    auto *body = new QVBoxLayout(this);
    const int padding = scaled(notice ? 12 : 18);
    body->setContentsMargins(padding, padding, padding, padding);
    body->setSpacing(scaled(12));
    auto *top = new QHBoxLayout;
    top->setSpacing(scaled(10));
    if (!symbol.isEmpty() || element.contains("monogram")) {
        auto *mark = new PageMark(tone, symbol, mark_shape::tile, this);
        mark->setText(element.value("monogram").toString());
        top->addWidget(mark, 0, Qt::AlignVCenter);
    }
    if (notice || stat) {
        description = label({}, this);
        description->setProperty("muted", true);
        top->addWidget(description, 1);
    } else {
        title = label({}, this);
        title->setProperty("subheading", true);
        top->addWidget(title, 3);
        if (element.contains("badge")) {
            badge = new PageMark("neutral", {}, mark_shape::caption, this);
            badge->setProperty("caption", true);
            badge->setProperty("muted", true);
            top->addWidget(badge, 1);
        }
    }
    body->addLayout(top);
    if (title && element.contains("text")) {
        description = label({}, this);
        description->setProperty("muted", true);
        body->addWidget(description);
    }
    if (!notice)
        body->addStretch();
    if (stat) {
        value = label({}, this);
        value->setProperty("heading", true);
        body->addWidget(value);
    } else if (element.contains("value")) {
        value = new PageMark(tone, element.value("valueIcon").toString(), mark_shape::pill, this);
        body->addWidget(value, 0, Qt::AlignLeft);
    }
    if (action) {
        action->setCursor(Qt::PointingHandCursor);
        body->addWidget(action);
    }
    set_fields(element);
}

void PageBlock::set_fields(const QJsonObject &element) {
    if (title)
        title->setText(element.value("title").toString());
    if (description)
        description->setText(element.value("text").toString());
    if (value) {
        value->setText(element.value("value").toString());
        value->setToolTip(value->text().toHtmlEscaped());
    }
    if (badge) {
        badge->setText(element.value("badge").toString());
        badge->setToolTip(badge->text().toHtmlEscaped());
    }
    if (action)
        action->setEnabled(element.value("enabled").toBool(true));
}
}
