#ifndef FORADECK_UI_HELPERS_H
#define FORADECK_UI_HELPERS_H

#include <functional>
#include <initializer_list>
#include <QDialog>
#include <QDir>
#include <QDragEnterEvent>
#include <QEvent>
#include <QFrame>
#include <QImage>
#include <QLabel>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QPushButton>
#include <QResizeEvent>
#include <QScreen>
#include <QScrollArea>
#include <QUrl>
#include <QVariantAnimation>
#include <QVBoxLayout>
#include <utility>

#include "appearance.h"
#include "localization.h"
#include "PlatformIntegration.h"
#include "PluginPresentation.h"
#include "UiRegistry.h"

namespace ui_helpers {
// A recipient can request the actual data after the originating dialog closes.
// Check every format, including file manager copy instructions and plain text.
class FileMimeData final : public QMimeData {
    const std::function<bool()> current;

protected:
    QVariant retrieveData(const QString &type, QMetaType preferred) const override {
        return current() ? QMimeData::retrieveData(type, preferred) : QVariant{};
    }

public:
    explicit FileMimeData(std::function<bool()> check) : current(std::move(check)) {}
};

// The recipient owns the data. A file manager must treat pasting these URLs as a copy.
inline QMimeData *file_mime_data(const QStringList &paths, std::function<bool()> current) {
    QList<QUrl> urls;
    for (const auto &path : paths) {
        if (!QDir::isAbsolutePath(path) || path.startsWith(':') || path.contains(QChar::Null))
            return nullptr;
        urls.append(QUrl::fromLocalFile(path));
    }
    if (urls.isEmpty())
        return nullptr;
    auto *data = new FileMimeData(std::move(current));
    data->setUrls(urls);
#ifdef Q_OS_LINUX
    QByteArray copied("copy");
    for (const auto &url : std::as_const(urls))
        copied += '\n' + url.toEncoded();
    data->setData("x-special/gnome-copied-files", copied);
    data->setData("application/x-kde-cutselection", "0");
#endif
    return data;
}

inline QStringList local_drop_paths(const QDropEvent &event) {
    if (!event.possibleActions().testFlag(Qt::CopyAction) || !event.mimeData()->hasUrls())
        return {};
    QStringList paths;
    for (const auto &url : event.mimeData()->urls()) {
        const auto path = url.toLocalFile();
        if (!url.isLocalFile() || !QDir::isAbsolutePath(path))
            return {};
        paths.append(path);
    }
    return paths;
}

class WidgetMotion : public QVariantAnimation {
    QWidget *owner;

    void settle() {
        if (state() == Running) {
            stop();
            setCurrentTime(duration());
        }
    }

protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (watched == owner && event->type() == QEvent::Hide)
            settle();
        return QVariantAnimation::eventFilter(watched, event);
    }

public:
    WidgetMotion(QWidget *widget, int milliseconds) : QVariantAnimation(widget), owner(widget) {
        setDuration(milliseconds);
        setEasingCurve(QEasingCurve::OutCubic);
        owner->installEventFilter(this);
        connect(this, &QVariantAnimation::valueChanged, owner, [this] {
            if (state() == Running && !desktop_platform::animations_enabled())
                settle();
        });
    }

    void move(const QVariant &from, const QVariant &to, bool animate = true) {
        stop();
        setStartValue(from);
        setEndValue(to);
        if (animate && from != to && owner->isVisible() && desktop_platform::animations_enabled())
            start();
        else
            setCurrentTime(duration());
    }
};

inline QList<QKeySequence> shortcut_sequences(const QKeySequence &sequence) {
    if (sequence.isEmpty())
        return {};
    QList<QKeySequence> result{sequence};
    if (sequence.count() == 1) {
        const auto combination = sequence[0];
        if (combination.key() == Qt::Key_Return || combination.key() == Qt::Key_Enter)
            result.append(
                QKeySequence(QKeyCombination(combination.keyboardModifiers(),
                                             combination.key() == Qt::Key_Return ? Qt::Key_Enter : Qt::Key_Return)));
    }
    return result;
}

class AnimatedReveal : public QWidget {
protected:
    QWidget *contents;

private:
    QVariantAnimation *animation;
    int spacing;
    int displayed_height = 0;
    bool expanded = false;

    int preferred_height() const {
        const auto height =
            contents->hasHeightForWidth() ? contents->heightForWidth(width()) : contents->sizeHint().height();
        return qMax(height, contents->minimumSizeHint().height()) + spacing;
    }

    void update_height() {
        const auto target = expanded ? preferred_height() : 0;
        if (animation->state() == QAbstractAnimation::Running && animation->endValue().toInt() == target)
            return;
        animation->stop();
        if (!window()->isVisible() || !desktop_platform::animations_enabled() || target == displayed_height) {
            displayed_height = target;
            updateGeometry();
            if (!expanded)
                hide();
            return;
        }
        animation->setStartValue(displayed_height);
        animation->setEndValue(target);
        animation->start();
    }

protected:
    bool eventFilter(QObject *const object, QEvent *const event) override {
        if (object == contents && event->type() == QEvent::LayoutRequest)
            update_height();
        return QWidget::eventFilter(object, event);
    }

    void resizeEvent(QResizeEvent *const event) override {
        QWidget::resizeEvent(event);
        // Content retains its full height while the parent reveals it smoothly without compressing the text.
        contents->setGeometry(0, spacing, width(), preferred_height() - spacing);
        update_height();
    }

public:
    explicit AnimatedReveal(QWidget *const contents, const int spacing = 0, QWidget *const parent = nullptr)
        : QWidget(parent), contents(contents), animation(new QVariantAnimation(this)), spacing(spacing) {
        contents->setParent(this);
        contents->installEventFilter(this);
        contents->show();
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        animation->setDuration(180);
        animation->setEasingCurve(QEasingCurve::OutCubic);
        connect(animation, &QVariantAnimation::valueChanged, this, [this](const QVariant &value) {
            displayed_height = value.toInt();
            updateGeometry();
        });
        connect(animation, &QVariantAnimation::finished, this, [this] {
            if (!expanded)
                hide();
        });
        hide();
    }

    QSize sizeHint() const override { return {contents->sizeHint().width(), displayed_height}; }
    QSize minimumSizeHint() const override { return {contents->minimumSizeHint().width(), 0}; }

    void set_expanded(const bool value) {
        expanded = value;
        if (expanded) {
            contents->ensurePolished();
            show();
        }
        update_height();
    }
};

class TransitionOverlay : public QWidget {
public:
    QPixmap snapshot;
    QPixmap previous_snapshot;
    qreal opacity = 1.0;
    int direction = 0;

    explicit TransitionOverlay(QWidget *const parent) : QWidget(parent) {
        setAttribute(Qt::WA_TransparentForMouseEvents);
        hide();
    }

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter painter(this);
        const int distance = qRound(width() * 0.025) * direction;
        if (snapshot.isNull()) {
            // Fade the previous page over the live destination while its results arrive.
            painter.setOpacity(1.0 - opacity);
            painter.drawPixmap(rect().translated(qRound(-distance * opacity), 0), previous_snapshot);
            return;
        }
        painter.fillRect(rect(), parentWidget()->palette().brush(parentWidget()->backgroundRole()));
        if (!previous_snapshot.isNull()) {
            painter.setOpacity(1.0);
            painter.drawPixmap(rect().translated(qRound(-distance * opacity), 0), previous_snapshot);
        }
        painter.setOpacity(opacity);
        painter.drawPixmap(rect().translated(qRound(distance * (1.0 - opacity)), 0), snapshot);
    }
};

class PageTransition : public QWidget {
private:
    QWidget *contents;
    TransitionOverlay *overlay;
    QVariantAnimation *animation;

protected:
    void resizeEvent(QResizeEvent *const event) override {
        animation->stop();
        overlay->hide();
        overlay->snapshot = QPixmap{};
        overlay->previous_snapshot = QPixmap{};
        QWidget::resizeEvent(event);
    }

public:
    explicit PageTransition(QWidget *const contents)
        : contents(contents), overlay(new TransitionOverlay(this)), animation(new QVariantAnimation(this)) {
        setObjectName("page_transition");
        setAutoFillBackground(true);
        setBackgroundRole(QPalette::Base);
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(contents);
        animation->setDuration(140);
        animation->setStartValue(0.88);
        animation->setEndValue(1.0);
        animation->setEasingCurve(QEasingCurve::OutCubic);
        connect(animation, &QVariantAnimation::valueChanged, this, [this](const QVariant &value) {
            overlay->opacity = value.toReal();
            overlay->update();
        });
        connect(animation, &QVariantAnimation::finished, this, [this] {
            overlay->hide();
            overlay->snapshot = QPixmap{};
            overlay->previous_snapshot = QPixmap{};
        });
    }

    void transition_to(const std::function<void()> &change, const int direction = 0, const bool live_contents = false) {
        const bool animate = isVisible() && desktop_platform::animations_enabled();
        // Include an in-flight transition so rapid reversals start from the displayed frame.
        const auto previous = animate ? grab() : QPixmap{};
        animation->stop();
        overlay->hide();
        overlay->snapshot = QPixmap{};
        overlay->previous_snapshot = QPixmap{};
        change();
        layout()->activate();
        if (!animate)
            return;
        overlay->previous_snapshot = previous;
        if (!live_contents)
            overlay->snapshot = grab();
        overlay->direction = direction;
        overlay->setGeometry(rect());
        overlay->opacity = 0.0;
        animation->setDuration(220);
        animation->setStartValue(0.0);
        overlay->show();
        overlay->raise();
        animation->start();
    }

    void start() {
        animation->stop();
        overlay->hide();
        overlay->snapshot = QPixmap{};
        overlay->previous_snapshot = QPixmap{};
        if (!contents->isVisible() || !desktop_platform::animations_enabled())
            return;
        overlay->snapshot = grab();
        overlay->direction = 0;
        animation->setDuration(140);
        animation->setStartValue(0.88);
        overlay->setGeometry(rect());
        overlay->opacity = animation->startValue().toReal();
        overlay->show();
        overlay->raise();
        animation->start();
    }
};

// A toolbar wraps controls using their native text and scale-dependent size hints.
class AdaptiveToolbar : public QLayout {
    QList<QLayoutItem *> items;
    QList<int> stretches;

    int arrange(const QRect &rect, bool apply) const {
        const auto margins = contentsMargins();
        const auto area = rect.adjusted(margins.left(), margins.top(), -margins.right(), -margins.bottom());
        const int gap = qMax(0, spacing());
        int y = area.top();
        int first = 0;
        while (first < items.size()) {
            int last = first;
            int used = 0;
            int row_height = 0;
            int stretch_total = 0;
            while (last < items.size()) {
                auto *item = items[last];
                if (item->isEmpty()) {
                    ++last;
                    continue;
                }
                const auto hint = item->sizeHint().expandedTo(item->minimumSize());
                const int width = qMin(area.width(), hint.width());
                if (used > 0 && used + gap + width > area.width())
                    break;
                used += (used ? gap : 0) + width;
                row_height = qMax(row_height, item->hasHeightForWidth() ? item->heightForWidth(width) : hint.height());
                stretch_total += stretches[last];
                ++last;
            }
            int x = area.left();
            int remaining = qMax(0, area.width() - used);
            for (int index = first; index < last; ++index) {
                auto *item = items[index];
                if (item->isEmpty())
                    continue;
                int width = qMin(area.width(), item->sizeHint().expandedTo(item->minimumSize()).width());
                if (stretch_total > 0 && stretches[index] > 0) {
                    const int extra = remaining * stretches[index] / stretch_total;
                    width += extra;
                    remaining -= extra;
                    stretch_total -= stretches[index];
                }
                if (apply)
                    item->setGeometry(QRect(x, y, width, row_height));
                x += width + gap;
            }
            y += row_height + gap;
            first = last;
        }
        return y - area.top() - (items.isEmpty() ? 0 : gap) + margins.top() + margins.bottom();
    }

public:
    AdaptiveToolbar() {
        setContentsMargins(0, 0, 0, 0);
        setSpacing(8);
    }
    ~AdaptiveToolbar() override {
        while (auto *item = takeAt(0))
            delete item;
    }
    void addItem(QLayoutItem *item) override {
        items.append(item);
        stretches.append(0);
        invalidate();
    }
    void addWidget(QWidget *widget, int stretch = 0) {
        addChildWidget(widget);
        addItem(new QWidgetItem(widget));
        stretches.last() = stretch;
    }
    int count() const override { return static_cast<int>(items.size()); }
    QLayoutItem *itemAt(int index) const override { return items.value(index); }
    QLayoutItem *takeAt(int index) override {
        if (index < 0 || index >= items.size())
            return nullptr;
        stretches.removeAt(index);
        return items.takeAt(index);
    }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override { return arrange(QRect(0, 0, width, 0), false); }
    QSize minimumSize() const override {
        QSize result;
        for (const auto *item : items)
            if (!item->isEmpty())
                result = result.expandedTo(item->minimumSize());
        return result + QSize(contentsMargins().left() + contentsMargins().right(),
                              contentsMargins().top() + contentsMargins().bottom());
    }
    QSize sizeHint() const override {
        int width = 0;
        for (const auto *item : items)
            if (!item->isEmpty())
                width += item->sizeHint().width() + qMax(0, spacing());
        return {width, heightForWidth(width)};
    }
    void setGeometry(const QRect &rect) override {
        QLayout::setGeometry(rect);
        arrange(rect, true);
    }
};

inline QLabel *label(const QString &text, const char *const property = nullptr) {
    auto *result = new QLabel(text);
    result->setTextFormat(Qt::PlainText);
    result->setWordWrap(true);
    if (property)
        result->setProperty(property, true);
    return result;
}

inline QLabel *icon_badge(const QString &name, int size, const QImage &image = {}) {
    auto *icon = new QLabel;
    icon->setProperty("icon_badge", true);
    icon->setAlignment(Qt::AlignCenter);
    icon->setFixedSize(size, size);
    const int glyph = size * 3 / 5;
    if (image.isNull()) {
        icon->setProperty("accent_icon", name);
        icon->setPixmap(appearance::icon(name, icon->palette().color(QPalette::Link)).pixmap(glyph, glyph));
    } else {
        icon->setPixmap(QIcon(QPixmap::fromImage(image)).pixmap(QSize(glyph, glyph), icon->devicePixelRatioF()));
    }
    return icon;
}

inline QVBoxLayout *settings_layout(QWidget *page, const QString &title) {
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(20, 14, 20, 18);
    layout->setSpacing(10);
    layout->addWidget(label(title, "heading"));
    layout->addSpacing(2);
    return layout;
}

inline void settings_section(QVBoxLayout *layout, const QString &title) {
    layout->addSpacing(4);
    auto *divider = new QFrame;
    divider->setObjectName("settings_divider");
    divider->setFixedHeight(1);
    layout->addWidget(divider);
    layout->addWidget(label(title, "subheading"));
}

inline void settings_actions(QVBoxLayout *layout, std::initializer_list<QPushButton *> buttons) {
    auto *row = new AdaptiveToolbar;
    for (auto *action : buttons)
        row->addWidget(action);
    layout->addLayout(row);
}

inline QPushButton *button(const QString &text, const char *const property = nullptr, const QString &icon_name = {}) {
    auto *result = new QPushButton(text);
    if (property)
        result->setProperty(property, true);
    if (!icon_name.isEmpty()) {
        result->setProperty("appearance_icon", icon_name);
        result->setIcon(appearance::icon(icon_name, result->property("primary").toBool()
                                                        ? QColor("#181A1D")
                                                        : result->palette().color(QPalette::PlaceholderText)));
        const auto size = qRound(qMax(14, result->font().pixelSize()) * 20 / 14.0);
        result->setIconSize({size, size});
    }
    return result;
}
inline QPushButton *action_button(QAction *const action, const bool quiet = false, const QString &text = {},
                                  const bool primary = false) {
    auto *result = button(text.isNull() ? action->text() : text, quiet ? "quiet" : nullptr);
    if (primary)
        result->setProperty("primary", true);
    result->setProperty("icon_only", !text.isNull() && text.isEmpty());
    if (result->property("icon_only").toBool())
        result->setFixedWidth(qRound(qMax(14, result->font().pixelSize()) * 44 / 14.0));
    result->setIconSize(QSize(qRound(qMax(14, result->font().pixelSize()) * 20 / 14.0),
                              qRound(qMax(14, result->font().pixelSize()) * 20 / 14.0)));
    QObject::connect(result, &QPushButton::clicked, action, &QAction::trigger);
    const auto refresh = [action, result, text] {
        result->setText(text.isNull() ? action->text() : text);
        result->setEnabled(action->isEnabled());
        const auto icon_name = action->property("appearance_icon");
        if (result->property("primary").toBool() && !icon_name.toString().isEmpty()) {
            result->setProperty("appearance_icon", icon_name);
            const QColor themed(PluginPresentation::widget_palette(*result).value("accentText").toString());
            result->setIcon(appearance::icon(icon_name.toString(), themed.isValid() ? themed : QColor("#181A1D")));
        } else {
            result->setIcon(action->icon());
        }
        result->setToolTip(action->toolTip());
        if (result->property("icon_only").toBool())
            result->setAccessibleName(action->text());
    };
    refresh();
    QObject::connect(action, &QAction::changed, result, refresh);
    return result;
}
inline QScrollArea *scroll(QWidget *const contents) {
    auto *result = new QScrollArea;
    result->setWidgetResizable(true);
    result->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
    result->setWidget(contents);
    // setWidget enables automatic filling with the shell color, even inside a dialog or a card.
    result->viewport()->setAutoFillBackground(false);
    contents->setAutoFillBackground(false);
    return result;
}
inline void field(QVBoxLayout *const layout, const QString &name, QWidget *const control) {
    auto *caption = label(name, "muted");
    caption->setBuddy(control);
    if (control->accessibleName().isEmpty())
        control->setAccessibleName(name);
    layout->addWidget(caption);
    layout->addWidget(control);
    layout->addSpacing(8);
}
inline void prepare_dialog(QDialog *const dialog, const ui_context &context, const QSize &preferred,
                           const QSize &minimum = QSize(360, 240)) {
    const auto available = dialog->screen()->availableGeometry().size() - QSize(32, 64);
    dialog->setSizeGripEnabled(true);
    dialog->setMinimumSize(QSize(appearance::scaled(*context.settings, minimum.width()),
                                 appearance::scaled(*context.settings, minimum.height()))
                               .boundedTo(available));
    dialog->resize(QSize(appearance::scaled(*context.settings, preferred.width()),
                         appearance::scaled(*context.settings, preferred.height()))
                       .boundedTo(available));
}
inline bool confirm(QWidget *const parent, const QString &title, const QString &text,
                    const QString &accept_text = QCoreApplication::translate("Fora.Deck", "Remove")) {
    QMessageBox dialog(QMessageBox::Question, title, text, QMessageBox::Yes | QMessageBox::Cancel, parent);
    dialog.setTextFormat(Qt::PlainText);
    dialog.button(QMessageBox::Yes)->setText(accept_text);
    dialog.button(QMessageBox::Cancel)->setText(QCoreApplication::translate("Fora.Deck", "Cancel"));
    dialog.setDefaultButton(QMessageBox::Cancel);
    dialog.setEscapeButton(QMessageBox::Cancel);
    return dialog.exec() == QMessageBox::Yes;
}
inline void open_dialog(const QString &id, const ui_context &context) {
    if (auto *existing = context.window->findChild<QWidget *>(id, Qt::FindDirectChildrenOnly)) {
        existing->show();
        existing->raise();
        existing->activateWindow();
        return;
    }
    auto *widget = context.registry->create(id, context, context.window);
    if (auto *dialog = qobject_cast<QDialog *>(widget)) {
        if (!dialog->property("fit_content").toBool()) {
            // This limit also applies to dialogs replaced by plugins.
            const auto available = (dialog->screen()->availableGeometry().size() - QSize(32, 64)).expandedTo({1, 1});
            const auto size_key = "dialogs/" + id + "/size";
            const auto saved = context.settings->value(size_key).toSize().boundedTo(available);
            auto size = dialog->size();
            if (saved.isValid() && !saved.isEmpty())
                size = QSize(appearance::scaled(*context.settings, saved.width()),
                             appearance::scaled(*context.settings, saved.height()));
            dialog->setMinimumSize(dialog->minimumSize().boundedTo(available));
            dialog->resize(size.boundedTo(available));
            dialog->setSizeGripEnabled(true);
            QObject::connect(dialog, &QDialog::finished, dialog, [dialog, settings = context.settings, size_key] {
                if (settings->property("profile_locked").toBool())
                    return;
                const auto scale = appearance::scaled(*settings, 100) / 100.0;
                settings->setValue(size_key, QSize(qRound(dialog->width() / scale), qRound(dialog->height() / scale)));
            });
        }
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setWindowModality(Qt::WindowModal);
        dialog->show();
    } else {
        widget->setWindowFlag(Qt::Window, true);
        widget->setAttribute(Qt::WA_DeleteOnClose);
        widget->show();
    }
}
}

#endif
