#include <QStyleOptionButton>
#include <QStylePainter>

#include "appearance.h"
#include "PlatformIntegration.h"
#include "PluginPresentation.h"
#include "SelectionButton.h"

SelectionButton::SelectionButton(const QString &text, QWidget *const parent)
    : QPushButton(text, parent), animation(this) {
    setProperty("navigation", true);
    setCheckable(true);
    setAutoDefault(false);
    setCursor(Qt::PointingHandCursor);
    setToolTip(text);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    animation.setDuration(140);
    animation.setEasingCurve(QEasingCurve::OutCubic);
    connect(&animation, &QVariantAnimation::valueChanged, this, [this](const QVariant &value) {
        selection_opacity = value.toReal();
        update();
    });
    connect(this, &QPushButton::toggled, this, [this](const bool checked) {
        animation.stop();
        if (!isVisible() || !desktop_platform::animations_enabled()) {
            selection_opacity = checked ? 1 : 0;
            update();
            return;
        }
        animation.setStartValue(selection_opacity);
        animation.setEndValue(checked ? 1.0 : 0.0);
        animation.start();
    });
}

void SelectionButton::paintEvent(QPaintEvent *) {
    QStyleOptionButton option;
    initStyleOption(&option);
    const auto colors = PluginPresentation::widget_palette(*this);
    const QColor selected(colors.value("accentText").toString(option.palette.color(QPalette::Link).name()));
    const auto icon_name = property("appearance_icon").toString();
    if (!icon_name.isEmpty()) {
        const QColor normal(colors.value("text").toString(option.palette.color(QPalette::PlaceholderText).name()));
        option.icon = appearance::icon(icon_name, isChecked() ? selected : normal,
                                       isChecked() ? appearance::icon_state::navigation_selected
                                                   : appearance::icon_state::navigation);
    }
    // Drawing through QStyle preserves support for plugin-provided styles.
    if (!(option.state & QStyle::State_KeyboardFocusChange))
        option.state &= ~QStyle::State_HasFocus;
    const auto state = option.state;
    QStylePainter painter(this);
    option.state &= ~QStyle::State_On;
    painter.drawControl(QStyle::CE_PushButtonBevel, option);
    if (selection_opacity > 0) {
        painter.save();
        painter.setOpacity(selection_opacity);
        option.state |= QStyle::State_On;
        painter.drawControl(QStyle::CE_PushButtonBevel, option);
        painter.setRenderHint(QPainter::Antialiasing);
        painter.setPen(Qt::NoPen);
        const QColor marker(colors.value("selectionMarker").toString());
        painter.setBrush(marker.isValid() ? marker : selected);
        const qreal scale = qMax(14, font().pixelSize()) / 14.0;
        const qreal marker_height = qMin(height() - 8.0, 20 * scale);
        painter.drawRoundedRect(QRectF(2, (height() - marker_height) / 2, 3 * scale, marker_height), 1.5 * scale,
                                1.5 * scale);
        painter.restore();
    }
    option.state = state;
    option.rect = style()->subElementRect(QStyle::SE_PushButtonContents, &option, this);
    // The style's size hint already includes the icon gap. Avoid shortening a label that fits at its natural width.
    if (width() < sizeHint().width())
        option.text = fontMetrics().elidedText(
            text(), Qt::ElideRight,
            qMax(0, option.rect.width() - (option.icon.isNull() ? 0 : option.iconSize.width() + 8)));
    painter.drawControl(QStyle::CE_PushButtonLabel, option);
}
