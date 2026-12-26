#include <algorithm>
#include <cmath>
#include <limits>
#include <QAbstractButton>
#include <QDateTime>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainterPath>

#include "Application.h"
#include "Heartbeat.h"
#include "PluginPresentation.h"
#include "UiHelpers.h"
#include "usage_charts.h"

namespace {
QString message(const char *text) {
    return QCoreApplication::translate("SystemMonitor", text);
}

QString time_text(qint64 timestamp) {
    return QDateTime::fromMSecsSinceEpoch(timestamp).time().toString("HH:mm:ss");
}
}

class UsageCharts::Chart final : public QAbstractButton {
public:
    enum class metric { cpu, memory, power };
    bool available = false;
    const metric kind;

    Chart(UsageCharts &owner, metric kind, const QString &title, const QString &id)
        : QAbstractButton(&owner), kind(kind), owner(owner) {
        setObjectName((owner.compact ? "application_" : "monitor_") + id + "_chart");
        setProperty("plugin_painted_control", true);
        setText(title);
        setCheckable(true);
        setMouseTracking(true);
        setFocusPolicy(Qt::StrongFocus);
        setCursor(Qt::PointingHandCursor);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        connect(this, &QAbstractButton::toggled, this, [this] {
            updateGeometry();
            this->owner.arrange();
        });
    }

    QSize sizeHint() const override {
        const auto line = fontMetrics().height();
        return {line * 11, isChecked() ? line * 12 + 26 : owner.compact ? line * 3 + 22 : line * 6 + 30};
    }

    QSize minimumSizeHint() const override { return {0, sizeHint().height()}; }

    void refresh() {
        const auto description = isChecked() ? message("Collapse chart") : message("Expand chart");
        setAccessibleName(text() + "  " + formatted(owner.current));
        setAccessibleDescription(description);
        setToolTip(description);
        update();
    }

private:
    UsageCharts &owner;
    QPoint hover{-1, -1};

    double value(const point &p) const {
        return kind == metric::cpu ? p.cpu : kind == metric::memory ? double(p.memory) : p.watts;
    }

    QString formatted(const point &p) const {
        if (value(p) < 0)
            return QStringLiteral("—");
        if (kind == metric::memory) {
            const auto used = locale().formattedDataSize(p.memory, 1);
            return p.total > 0 ? used + " / " + locale().formattedDataSize(p.total, 1) : used;
        }
        const auto number = locale().toString(value(p), 'f', 1);
        return kind == metric::cpu ? number + '%' : message("%1 W").arg(number);
    }

    bool event(QEvent *event) override {
        // The library binds Return to Launch. The focused chart owns its activation keys.
        if (event->type() == QEvent::ShortcutOverride) {
            const auto *key = static_cast<QKeyEvent *>(event);
            if (!(key->modifiers() & ~Qt::KeypadModifier) &&
                (key->key() == Qt::Key_Return || key->key() == Qt::Key_Enter || key->key() == Qt::Key_Space)) {
                event->accept();
                return true;
            }
        }
        return QAbstractButton::event(event);
    }

    void keyPressEvent(QKeyEvent *event) override {
        if (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter)
            click();
        else
            QAbstractButton::keyPressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent *event) override {
        hover = event->pos();
        update();
        QAbstractButton::mouseMoveEvent(event);
    }

    void leaveEvent(QEvent *event) override {
        hover = {-1, -1};
        update();
        QAbstractButton::leaveEvent(event);
    }

    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        const auto theme = PluginPresentation::widget_palette(*this);
        const auto color = [&](const char *key, QPalette::ColorRole role) {
            return QColor(theme.value(key).toString(palette().color(role).name()));
        };
        const auto ink = color("text", QPalette::Text);
        const auto muted = color("mutedText", QPalette::PlaceholderText);
        const auto accent = color("accent", QPalette::Link);
        const bool dark = ink.lightness() > 128;
        const auto stroke = kind == metric::cpu      ? accent
                            : kind == metric::memory ? QColor(dark ? "#63C9BE" : "#097975")
                                                     : QColor(dark ? "#E9B461" : "#995C07");
        auto surface = ink;
        surface.setAlpha(underMouse() ? 20 : 11);
        painter.setBrush(surface);
        painter.setPen(hasFocus() ? QPen(accent, 2) : QPen(Qt::NoPen));
        painter.drawRoundedRect(QRectF(rect()).adjusted(1, 1, -1, -1), 9, 9);
        const auto line = fontMetrics().height();
        const int pad = qMax(10, line * 2 / 3);
        const bool small = owner.compact && !isChecked();
        QRectF plot(pad, small ? line + 16 : 2 * line + 22, width() - 2 * pad,
                    height() - (small ? line + 27 : 3 * line + 30));
        if (plot.width() < 1 || plot.height() < 1)
            return;

        const auto &points = owner.samples;
        double maximum = kind == metric::cpu && !owner.compact ? 100.0 : 1.0;
        for (const auto &p : points)
            maximum = qMax(maximum, kind == metric::memory && p.total > 0 ? double(p.total) : value(p));
        if (kind == metric::power || owner.compact)
            maximum = std::ceil(maximum * 1.1);
        if (kind == metric::cpu)
            maximum = qMin(maximum, 100.0);
        auto axis = font();
        axis.setPixelSize(qMax(10, line * 2 / 3));
        if (isChecked() && !points.isEmpty()) {
            painter.setFont(axis);
            painter.setPen(muted);
            const auto tick = [&](double n) {
                if (kind == metric::memory) {
                    constexpr auto limit = std::numeric_limits<qint64>::max();
                    return locale().formattedDataSize(n >= double(limit) ? limit : qRound64(n), 1);
                }
                const auto number = locale().toString(n, 'f', n == std::floor(n) ? 0 : 1);
                return kind == metric::cpu ? number + '%' : message("%1 W").arg(number);
            };
            const auto top = tick(maximum);
            const auto middle = tick(maximum / 2);
            const int space =
                qMax(painter.fontMetrics().horizontalAdvance(top), painter.fontMetrics().horizontalAdvance(middle));
            if (space + 12 < plot.width() / 2) {
                plot.adjust(space + 10, line / 3.0, 0, -line / 3.0);
                const auto label = [&](qreal y, const QString &text) {
                    painter.drawText(QRectF(pad, y - line / 2.0, space, line), Qt::AlignRight | Qt::AlignVCenter, text);
                };
                label(plot.top(), top);
                label(plot.center().y(), middle);
                label(plot.bottom(), "0");
            }
        }
        auto grid = ink;
        grid.setAlpha(28);
        painter.setPen(QPen(grid, 1));
        for (int i = 0; i <= 2; ++i) {
            const auto y = plot.top() + i * plot.height() / 2;
            painter.drawLine(QPointF(plot.left(), y), QPointF(plot.right(), y));
        }
        const point *inspected = &owner.current;
        const auto start = points.isEmpty() ? 0 : points.constFirst().time;
        const auto end = points.isEmpty() ? 0 : points.constLast().time;
        const auto duration = qMax<qint64>(end - start, 1);
        const auto x_at = [&](const point &p) { return plot.right() - (end - p.time) * plot.width() / duration; };
        const auto y_at = [&](const point &p) { return plot.bottom() - plot.height() * value(p) / maximum; };
        QLinearGradient fill(plot.topLeft(), plot.bottomLeft());
        auto tint = stroke;
        tint.setAlpha(76);
        fill.setColorAt(0, tint);
        tint.setAlpha(8);
        fill.setColorAt(1, tint);
        QPolygonF segment;
        const auto draw_segment = [&] {
            if (segment.isEmpty())
                return;
            if (segment.size() > 1) {
                QPainterPath area;
                area.addPolygon(segment);
                area.lineTo(segment.last().x(), plot.bottom());
                area.lineTo(segment.first().x(), plot.bottom());
                painter.fillPath(area, fill);
            }
            painter.setPen(QPen(stroke, 2, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            if (segment.size() == 1)
                painter.drawPoint(segment.first());
            else
                painter.drawPolyline(segment);
            segment.clear();
        };
        auto distance = plot.width() + 1;
        for (const auto &p : points) {
            if (p.gap || value(p) < 0)
                draw_segment();
            const auto x = x_at(p);
            if (plot.contains(hover) && std::abs(hover.x() - x) < distance) {
                inspected = &p;
                distance = std::abs(hover.x() - x);
            }
            if (value(p) >= 0)
                segment.append(QPointF(x, y_at(p)));
        }
        draw_segment();
        if (inspected->time && inspected->time >= start && inspected->time <= end) {
            const auto x = x_at(*inspected);
            if (inspected->time != end) {
                painter.setPen(QPen(muted, 1, Qt::DashLine));
                painter.drawLine(QPointF(x, plot.top()), QPointF(x, plot.bottom()));
            }
            if (value(*inspected) >= 0) {
                painter.setPen(Qt::NoPen);
                painter.setBrush(stroke);
                painter.drawEllipse(QPointF(x, y_at(*inspected)), 3.5, 3.5);
            }
        }

        painter.setPen(Qt::NoPen);
        painter.setFont(font());
        painter.setBrush(stroke);
        painter.drawEllipse(QPointF(pad + 4, 9 + line / 2.0), 4, 4);
        painter.setPen(muted);
        const int label_width = fontMetrics().horizontalAdvance(text());
        painter.drawText(QRect(pad + 14, 9, label_width + 2, line), Qt::AlignVCenter, text());
        const int right = width() - pad;
        const int center = 9 + line / 2;
        const int delta = isChecked() ? -3 : 3;
        painter.setPen(QPen(muted, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawPolyline(QPolygon{QPoint(right - 12, center - delta), QPoint(right - 7, center + delta),
                                      QPoint(right - 2, center - delta)});
        if (!small && start) {
            painter.setFont(axis);
            const QRect ticks(qRound(plot.left()), height() - line - 5, qRound(plot.width()), line);
            if (end > start) {
                painter.drawText(ticks, Qt::AlignLeft | Qt::AlignVCenter, time_text(start));
                painter.drawText(ticks, Qt::AlignRight | Qt::AlignVCenter, time_text(end));
            }
            if (inspected->time > start && inspected->time < end &&
                ticks.width() > 3 * painter.fontMetrics().horizontalAdvance("00:00:00")) {
                painter.setPen(ink);
                painter.drawText(ticks, Qt::AlignCenter, time_text(inspected->time));
            }
        }
        auto number = font();
        number.setWeight(QFont::DemiBold);
        const int left = small ? pad + label_width + 22 : pad;
        const int space = right - left - (small ? 21 : 0);
        const auto value_text = formatted(*inspected);
        if (!small) {
            number.setPixelSize(line + 2);
            if (QFontMetrics(number).horizontalAdvance(value_text) > space)
                number.setPixelSize(font().pixelSize());
        }
        painter.setFont(number);
        painter.setPen(ink);
        painter.drawText(QRect(left, small ? 9 : line + 10, space, small ? line : line + 9), Qt::AlignVCenter,
                         painter.fontMetrics().elidedText(value_text, Qt::ElideRight, space));
    }
};

UsageCharts::UsageCharts(scope source, QWidget *parent) : QWidget(parent), compact(source == scope::application) {
    charts.append(new Chart(*this, Chart::metric::cpu, message("CPU"), "cpu"));
    charts.append(new Chart(*this, Chart::metric::memory, message("Memory"), "memory"));
    if (compact) {
        auto *column = new QVBoxLayout(this);
        column->setContentsMargins(0, 0, 0, 0);
        column->setSpacing(6);
        for (auto *chart : charts)
            column->addWidget(chart);
    } else {
        charts.append(new Chart(*this, Chart::metric::power, message("CPU power"), "power"));
        auto *row = new ui_helpers::AdaptiveToolbar;
        for (auto *chart : charts)
            row->addWidget(chart, 1);
        setLayout(row);
    }
    // The system toolbar can wrap onto multiple rows, each as tall as one chart.
    setSizePolicy(QSizePolicy::Expanding, compact ? QSizePolicy::Fixed : QSizePolicy::Preferred);
}

void UsageCharts::arrange() {
    const bool expanded = std::ranges::any_of(charts, &Chart::isChecked);
    for (auto *chart : std::as_const(charts)) {
        chart->setVisible(chart->available && (!expanded || chart->isChecked()));
        chart->refresh();
    }
    layout()->invalidate();
    updateGeometry();
}

void UsageCharts::refresh(bool cpu, bool memory) {
    charts[0]->available = cpu;
    charts[1]->available = memory;
    if (!compact)
        charts[2]->available = cpu && std::ranges::any_of(samples, [](const auto &p) { return p.watts >= 0; });
    for (auto *chart : std::as_const(charts))
        if (!chart->available)
            chart->setChecked(false);
    arrange();
    setVisible(cpu || memory);
}

void UsageCharts::append_live(const point &value) {
    if (!value.time)
        return;
    if (!samples.isEmpty() && value.time < samples.last().time)
        samples.clear();
    if (!samples.isEmpty() && value.time == samples.last().time)
        samples.removeLast();
    while (!samples.isEmpty() && (value.time - samples.first().time > 60000 || samples.size() >= 60))
        samples.removeFirst();
    auto next = value;
    if (!samples.isEmpty() && value.time - samples.last().time > UsageHistory::stale_ms)
        next.gap = true;
    samples.append(next);
}

void UsageCharts::set_system(const UsageHistory &buffer, qint64 selected_time, bool fresh, bool cpu, bool memory) {
    const auto sample = [](const UsageHistory::frame &frame) {
        return point{frame.timestamp_ms,       frame.cpu_percent, frame.memory_bytes,
                     frame.total_memory_bytes, frame.cpu_watts,   frame.gap};
    };
    if (history != bool(buffer.retention()) || !buffer.current().timestamp_ms)
        samples.clear();
    history = buffer.retention() != 0;
    current = fresh ? sample(buffer.current()) : point{};
    if (history) {
        samples.clear();
        for (const auto &frame : buffer.frames()) {
            samples.append(sample(frame));
            if (selected_time && frame.timestamp_ms == selected_time)
                current = samples.constLast();
        }
    } else {
        append_live(current);
        for (auto &p : samples) {
            if (!cpu)
                p.watts = p.cpu = -1;
            if (!memory)
                p.total = p.memory = -1;
        }
    }
    refresh(cpu, memory);
}

void UsageCharts::set_application(const app_record *record, bool cpu, bool memory, qint64 timestamp_ms) {
    if (!record || !record->running || (!cpu && !memory)) {
        application_id = 0;
        samples.clear();
        hide();
        return;
    }
    const auto path = Application::process_path(*record);
    if (application_id != record->id || application_path != path) {
        application_id = record->id;
        application_path = path;
        samples.clear();
        for (auto *chart : std::as_const(charts))
            chart->setChecked(false);
    }
    current = {timestamp_ms, cpu ? record->cpu_percent : -1, memory ? record->memory_bytes : -1};
    if (samples.isEmpty() && !timestamp_ms)
        current.time = QDateTime::currentMSecsSinceEpoch();
    if (!current.time)
        current.time = samples.constLast().time;
    if (timestamp_ms || samples.isEmpty())
        append_live(current);
    for (auto &p : samples) {
        if (!cpu)
            p.cpu = -1;
        if (!memory)
            p.memory = -1;
    }
    refresh(cpu, memory);
}

void UsageCharts::hideEvent(QHideEvent *event) {
    samples.clear();
    QWidget::hideEvent(event);
}
