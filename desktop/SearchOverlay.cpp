#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QCursor>
#include <QDialog>
#include <QGraphicsOpacityEffect>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPainterPath>
#include <QScreen>
#include <QTimer>
#include <QToolButton>
#include <QVariantAnimation>
#include <QVBoxLayout>
#include <QWindow>

#include "appearance.h"
#include "attachments.h"
#include "DesktopService.h"
#include "NotificationBanner.h"
#include "PlatformIntegration.h"
#include "PluginPresentation.h"
#include "SearchOverlay.h"
#include "SearchResults.h"
#include "SearchTools.h"
#include "UiHelpers.h"

SearchOverlay::SearchOverlay(DesktopService &service, QWidget *const parent)
    : QWidget(parent,
#ifdef Q_OS_WIN
              Qt::Tool |
#else
              Qt::Window |
#endif
                  Qt::FramelessWindowHint),
      service(service), contents(new QWidget(this)), input(new QLineEdit), shortcut_hint(new QLabel),
      open_button(new QToolButton), results(new SearchResults(service, *input, true)),
      notice(new NotificationBanner(service.settings, 0, 7000)), opacity(new QGraphicsOpacityEffect(contents)),
      reveal(new QVariantAnimation(this)), height_animation(new QVariantAnimation(this)),
      activation_check(new QTimer(this)) {
    setObjectName("search_overlay");
    results->set_search_active(false);
    setWindowTitle(QCoreApplication::translate("Fora.Deck", "Quick search"));
    setAttribute(Qt::WA_TranslucentBackground);
    auto *dismiss = new QAction(this);
    dismiss->setShortcut(QKeySequence(Qt::Key_Escape));
    addAction(dismiss);
    connect(dismiss, &QAction::triggered, this, &QWidget::hide);
    contents->setObjectName("overlay_contents");
    contents->setGraphicsEffect(opacity);
    auto *layout = new QVBoxLayout(contents);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(4);
    auto *row = new QHBoxLayout;
    row->setSpacing(8);
    input->setObjectName("overlay_search_input");
    input->setMaxLength(static_cast<int>(catalog_limits::text_length));
    input->setPlaceholderText(QCoreApplication::translate("Workspaces", "Search · @ for workspaces"));
    input->setAccessibleName(
        QCoreApplication::translate("Fora.Deck", "Search applications and files, calculate or enter a path"));
    input->setToolTip(
        QCoreApplication::translate("Fora.Deck", "#tag includes a tag; -#tag excludes it. All conditions apply."));
    input->setClearButtonEnabled(true);
    auto *search_icon = input->addAction(appearance::icon("search"), QLineEdit::LeadingPosition);
    search_icon->setObjectName("overlay_search_icon");
    row->addWidget(input, 1);
    auto *monitor = new QToolButton;
    monitor->setObjectName("overlay_monitor");
    monitor->setAccessibleName(QCoreApplication::translate("SystemMonitor", "Running"));
    monitor->setToolTip(monitor->accessibleName());
    monitor->setCursor(Qt::PointingHandCursor);
    monitor->setFocusPolicy(Qt::StrongFocus);
    row->addWidget(monitor);
    connect(monitor, &QToolButton::clicked, this, [this] {
        hide();
        emit open_monitor();
    });
    open_button->setIcon(appearance::icon("external"));
    open_button->setObjectName("open_library");
    open_button->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Open Fora.Deck"));
    open_button->setToolTip(open_button->accessibleName());
    open_button->setCursor(Qt::PointingHandCursor);
    row->addWidget(open_button);
    layout->addLayout(row);
    auto *mode = new QVBoxLayout;
    auto *sources = file_search_switch(service, contents, results);
    sources->setObjectName("quick_sources");
    mode->addWidget(sources);
    mode->addWidget(file_filter_controls(service, *input, sources, contents, results));
    auto *attachments = ui_helpers::button({}, "quiet", "copy");
    attachments->setObjectName("open_attachments");
    connect(service.attachments, &AttachmentSet::changed, this, &SearchOverlay::refresh_attachments);
    connect(&service, &DesktopService::profile_state_changed, this, &SearchOverlay::refresh_attachments);
    connect(attachments, &QPushButton::clicked, this, [this] { this->service.attachments->show(this); });
    // Let the attachment counter share a wrapped row with the source selector.
    sources->layout()->addWidget(attachments);
    layout->addLayout(mode);
    layout->addWidget(results);
    layout->addWidget(results->action_bar(contents));
    layout->addWidget(notice);
    shortcut_hint->setProperty("caption", true);
    shortcut_hint->setWordWrap(true);
    layout->addWidget(shortcut_hint);
    contents->installEventFilter(this);
    connect(&service, &DesktopService::message, notice, [this](const QString &message) {
        if (isVisible()) {
            activation_notice = false;
            notice->show_message(message);
        }
    });
    connect(open_button, &QToolButton::clicked, this, [this] {
        // Hiding the overlay clears its sample. Capture both the image and its previous text first.
        const auto query = results->query_without_sample();
        const auto sample = results->current_sample();
        results->apply_quick_mode();
        hide();
        emit open_library(query, sample);
    });
    connect(results, &SearchResults::height_changed, this, &SearchOverlay::update_height);
    connect(results->selectionModel(), &QItemSelectionModel::currentChanged, this, &SearchOverlay::refresh_shortcuts);
    connect(results, &SearchResults::dismissed, this, &QWidget::hide);
    connect(results, &SearchResults::application_activated, this, &QWidget::hide);
    connect(results, &SearchResults::workspace_activated, this, [this] {
        hide();
        emit open_workspaces();
    });
    connect(&service, &DesktopService::appearance_changed, this, &SearchOverlay::refresh_appearance);
    connect(&service, &DesktopService::theme_images_changed, this, &SearchOverlay::refresh_appearance);
    reveal->setDuration(200);
    reveal->setStartValue(0.0);
    reveal->setEndValue(1.0);
    // A fast launch followed by a long, quiet settle, without spring overshoot.
    reveal->setEasingCurve(QEasingCurve::OutQuint);
    connect(reveal, &QVariantAnimation::valueChanged, this, [this](const QVariant &value) {
        progress = value.toReal();
        update_surface();
    });
    connect(reveal, &QVariantAnimation::finished, this, [this] {
        progress = 1;
        update_surface();
    });
    activation_check->setSingleShot(true);
    activation_check->setInterval(700);
    connect(activation_check, &QTimer::timeout, this, [this] {
        if (isVisible() && !isActiveWindow() && QGuiApplication::platformName().startsWith("wayland")) {
            activation_notice = true;
            notice->show_message(QCoreApplication::translate(
                "Fora.Deck",
                "Wayland did not activate quick search. Click the search field or assign foradeck --overlay "
                "in the system keyboard settings."));
        }
    });
    height_animation->setDuration(140);
    height_animation->setEasingCurve(QEasingCurve::OutCubic);
    connect(height_animation, &QVariantAnimation::valueChanged, this, [this](const QVariant &value) {
        surface_height = value.toReal();
        update_surface();
    });
    connect(height_animation, &QVariantAnimation::finished, this,
            [this] { resize(width(), qMin(qRound(surface_height) + 16, screen()->availableGeometry().height())); });
    if (auto *presentation = service.findChild<PluginPresentation *>(QString{}, Qt::FindDirectChildrenOnly)) {
        presentation->apply_region("quick_search", contents,
                                   {{"search", row},
                                    {"mode", mode},
                                    {"results", layout->itemAt(layout->indexOf(results))},
                                    {"shortcuts", layout->itemAt(layout->indexOf(shortcut_hint))}});
        connect(presentation, &PluginPresentation::changed, this, [this] { update_height(); }, Qt::QueuedConnection);
    }
    refresh_appearance();
    hide();
}

void SearchOverlay::refresh_attachments() {
    auto *attachments = contents->findChild<QPushButton *>("open_attachments");
    const auto size = service.attachments->size();
    const auto caption = QCoreApplication::translate("Fora.Deck", "Attachments · %1").arg(size);
    attachments->setAccessibleName(caption);
    attachments->setToolTip(caption);
    attachments->setText(screen()->availableGeometry().width() < appearance::scaled(service.settings, 380)
                             ? QString::number(size)
                             : caption);
    attachments->setEnabled(!service.profile_busy() && !service.restart_required());
}

void SearchOverlay::refresh_shortcuts() {
    const auto shortcut =
        QKeySequence::fromString(
            service.settings.value("shortcuts/overlay", desktop_platform::default_overlay_shortcut()).toString(),
            QKeySequence::PortableText)
            .toString(QKeySequence::NativeText);
    QStringList hints{QCoreApplication::translate("Fora.Deck", "↑↓ Select")};
    if (results->reveals_selection())
        hints.append(QCoreApplication::translate("Fora.Deck", "Enter Show in folder"));
    else {
        hints.append(QCoreApplication::translate("Fora.Deck", "Enter Open"));
        hints.append(QCoreApplication::translate("Fora.Deck", "F3 Preview"));
    }
    hints.append(QCoreApplication::translate("Fora.Deck", "Tab Actions"));
    hints.append(QCoreApplication::translate("Fora.Deck", "Esc Close"));
    if (!shortcut.isEmpty())
        hints.append(QCoreApplication::translate("Fora.Deck", "%1 Quick search").arg(shortcut));
    for (auto &hint : hints)
        hint.replace(' ', QChar(0x00a0));
    shortcut_hint->setText(hints.join("    "));
}

void SearchOverlay::refresh_appearance() {
    refresh_attachments();
    setWindowIcon(QGuiApplication::windowIcon());
    notice->refresh_appearance();
    refresh_shortcuts();
    input->findChild<QAction *>("overlay_search_icon")->setIcon(appearance::icon("search"));
    open_button->setIcon(appearance::icon("library"));
    const auto available = screen()->availableGeometry();
    // A tall header and several wrapped action rows can otherwise leave no space for a single match.
    const bool compact = available.height() < appearance::scaled(service.settings, 400) &&
                         available.width() < appearance::scaled(service.settings, 640);
    inset = compact ? 12 : appearance::scaled(service.settings, 16);
    header_height = appearance::scaled(service.settings, compact ? 40 : 52);
    shortcut_hint->setMaximumHeight(compact ? 0 : QWIDGETSIZE_MAX);
    const auto *bar = contents->findChild<QWidget *>("result_actions", Qt::FindDirectChildrenOnly);
    const auto compact_action = [this, compact, bar](const char *name, const char *icon, const QString &caption = {}) {
        auto *button = bar->findChild<QPushButton *>(name, Qt::FindDirectChildrenOnly);
        if (button->accessibleName().isEmpty())
            button->setAccessibleName(button->text());
        button->setToolTip(button->accessibleName());
        button->setText(compact ? caption : button->accessibleName());
        button->setIcon(compact && icon ? appearance::icon(icon) : QIcon{});
        const auto size = appearance::scaled(service.settings, 20);
        button->setIconSize(QSize(size, size));
    };
    const bool labels = available.width() >= appearance::scaled(service.settings, 380);
    compact_action("preview_file", nullptr, "F3");
    compact_action("copy_excerpt", "copy", labels ? QCoreApplication::translate("Fora.Deck", "Text") : QString{});
    compact_action("add_attachment", "add", labels ? QCoreApplication::translate("Fora.Deck", "Attach") : QString{});
    compact_action("clear_recent", nullptr, QCoreApplication::translate("Fora.Deck", "Clear"));
    compact_action("reveal_name", "folder",
                   labels ? QCoreApplication::translate("Fora.Deck", "Show in folder") : QString{});
    input->setFixedHeight(header_height);
    open_button->setFixedSize(appearance::scaled(service.settings, 40), appearance::scaled(service.settings, 40));
    open_button->setIconSize(QSize(appearance::scaled(service.settings, 20), appearance::scaled(service.settings, 20)));
    auto *monitor = findChild<QToolButton *>("overlay_monitor");
    monitor->setIcon(appearance::icon("activity"));
    monitor->setFixedSize(open_button->size());
    monitor->setIconSize(open_button->iconSize());
    for (auto *control : input->findChildren<QAbstractButton *>())
        control->setIconSize(open_button->iconSize());
    auto font = input->font();
    font.setPixelSize(appearance::scaled(service.settings, 20));
    input->setFont(font);
    setStyleSheet(
        QStringLiteral(
            "QWidget#search_overlay, QWidget#overlay_contents { background: transparent; }"
            "QLineEdit#overlay_search_input { background: transparent; border: 2px solid transparent; padding: 0 6px; "
            "min-height: %1px; max-height: %1px; font-size: %3px; }"
            "QLineEdit#overlay_search_input:focus { border-color: %2; }"
            "QAbstractItemView#search_results { background: transparent; border: none; }"
            "QToolButton { border: 2px solid transparent; border-radius: 8px; background: transparent; }"
            "QToolButton[keyboard_focus=\"true\"]:focus { border-color: %2; }"
            "QToolButton:hover { background: rgba(135,140,150,35); }")
            .arg(header_height - 4)
            .arg(palette().color(QPalette::Link).name())
            .arg(appearance::scaled(service.settings, 20)));
    update_height();
}

void SearchOverlay::update_height() {
    // Resolve stylesheet constraints before measuring, including on the first show.
    const int old_height = results->height();
    const auto current = results->currentIndex();
    const bool follow_selection = current.isValid() && results->isVisible() &&
                                  results->viewport()->rect().intersects(results->visualRect(current));
    contents->ensurePolished();
    contents->layout()->activate();
    const auto available = screen()->availableGeometry();
    const auto content_width = qMax(1, width() - inset * 2);
    auto *sources = contents->findChild<QWidget *>("quick_sources", Qt::FindDirectChildrenOnly);
    // Give the banner the source row only when a full match would no longer fit.
    // Always count that row while measuring, even after hiding it, to avoid a layout loop.
    bool compressed = false;
    if (!notice->isHidden() && !results->isHidden()) {
        const auto *bar = contents->findChild<QWidget *>("result_actions", Qt::FindDirectChildrenOnly);
        const int action_height = bar->isHidden() ? 0 : bar->heightForWidth(content_width);
        const int hint_height = qMin(shortcut_hint->maximumHeight(), shortcut_hint->heightForWidth(content_width));
        const int controls = header_height + sources->heightForWidth(content_width) + notice->sizeHint().height() +
                             action_height + hint_height + 5 * contents->layout()->spacing();
        compressed = available.height() < inset * 2 + controls + appearance::scaled(service.settings, 60);
    }
    if (sources->isHidden() != compressed) {
        sources->setVisible(!compressed);
        contents->layout()->activate();
    }
    const auto natural_height = [&] {
        const auto *layout = contents->layout();
        return layout->hasHeightForWidth() ? layout->totalHeightForWidth(content_width) : layout->sizeHint().height();
    };
    const int natural_results_height = results->property("preferred_height").toInt();
    if (!results->isHidden() && natural_results_height > 0) {
        const int overhead = natural_height() - results->height();
        results->setFixedHeight(qMin(natural_results_height, qMax(0, available.height() - inset * 2 - overhead)));
        contents->layout()->activate();
    }
    const int content_height = natural_height();
    // The painted surface starts 8 px below the window; keep both inner insets equal.
    const qreal target = content_height + (inset - 8) * 2;
    const int desired_height = qMin(qRound(target) + 16, available.height());
    const bool animate =
        isVisible() && desktop_platform::animations_enabled() && progress >= 1 && surface_height != target;
    auto bounds = geometry();
    bounds.setHeight(animate ? qMax(desired_height, height()) : desired_height);
    // Keep the search field still unless the growing results would run off the screen.
    if (isVisible() && bounds.bottom() > available.bottom())
        bounds.moveTop(qMax(available.top(), available.bottom() - bounds.height() + 1));
    setGeometry(bounds);
    contents->setGeometry(inset, inset, content_width, content_height);
    // Keep an on-screen selection visible when a copy notification shrinks the result list.
    if (follow_selection && results->height() < old_height)
        results->scrollTo(current);
    height_animation->stop();
    if (animate) {
        height_animation->setStartValue(surface_height);
        height_animation->setEndValue(target);
        height_animation->start();
    } else {
        surface_height = target;
        update_surface();
    }
}

void SearchOverlay::update_surface() {
    // Children keep their final size while the existing reveal fades the surface.
    const qreal surface_width = width() - 16;
    const qreal animated_height = surface_height;
    const QRectF surface((width() - surface_width) / 2, 8 - 4 * (1 - progress), surface_width, animated_height);
    // Without an X11 compositor, alpha pixels outside the panel are displayed as black.
    // A native window shape removes those pixels; composited desktops keep the soft shadow.
    if (!translucent_surface) {
        QPainterPath window_clip;
        window_clip.addRoundedRect(surface, qMin(12.0, animated_height / 2), qMin(12.0, animated_height / 2));
        setMask(QRegion(window_clip.toFillPolygon().toPolygon()));
    } else if (!mask().isEmpty()) {
        clearMask();
    }
    QPainterPath clip;
    clip.addRoundedRect(surface.translated(-inset, -inset), qMin(12.0, animated_height / 2),
                        qMin(12.0, animated_height / 2));
    if (progress < 1)
        contents->setMask(QRegion(clip.toFillPolygon().toPolygon()));
    else
        contents->clearMask();
    const auto time = reveal->state() == QAbstractAnimation::Running ? reveal->currentTime() / 200.0 : 1.0;
    opacity->setOpacity(qBound(0.0, (time - 0.12) / 0.7, 1.0));
    update();
}

void SearchOverlay::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setOpacity(progress);
    const qreal surface_width = width() - 16;
    const qreal animated_height = surface_height;
    const QRectF surface((width() - surface_width) / 2, 8 - 4 * (1 - progress), surface_width, animated_height);
    const auto radius = qMin(12.0, animated_height / 2);
    const bool dark = appearance::is_dark(service.settings);
    for (int spread = 7; spread > 0; --spread) {
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(0, 0, 0, (dark ? 5 : 3) * spread / 2));
        painter.drawRoundedRect(surface.adjusted(-spread, -spread / 2.0, spread, spread), radius + spread,
                                radius + spread);
    }
    // The transparent widget stylesheet also clears its Base palette role.
    // Paint from the application palette so only the rounded margins stay transparent.
    auto colors = QApplication::palette();
    if (const auto *presentation = service.findChild<PluginPresentation *>(QString{}, Qt::FindDirectChildrenOnly))
        colors = presentation->popup_palette(colors);
    auto surface_color = colors.color(QPalette::Base);
    surface_color.setAlpha(255);
    painter.setBrush(surface_color);
    const auto border_color = colors.color(QPalette::Mid);
    painter.setPen(QPen(border_color, 1));
    painter.drawRoundedRect(surface, radius, radius);
    if (results->isVisible() && progress == 1) {
        painter.setPen(border_color);
        const auto separator_y = input->mapTo(this, QPoint(0, header_height + 2)).y();
        painter.drawLine(QPointF(inset, separator_y), QPointF(width() - inset, separator_y));
    }
}

void SearchOverlay::toggle() {
    if (isVisible())
        hide();
    else
        show_search();
}

void SearchOverlay::position_on_screen() {
    auto *target_screen = QGuiApplication::screenAt(QCursor::pos());
    if (!target_screen)
        target_screen = QGuiApplication::primaryScreen();
    const auto available = target_screen->availableGeometry();
    if (screen() != target_screen) {
        setScreen(target_screen);
        refresh_appearance();
    }
    resize(qMax(1, qMin(appearance::scaled(service.settings, 680), available.width() - 24)), height());
    update_height();
    move(available.center().x() - width() / 2,
         qBound(available.top(), available.top() + available.height() / 4, available.bottom() - height() + 1));
    // Create the native surface with the final bounds before mapping it.
    winId();
    windowHandle()->setGeometry(geometry());
}

void SearchOverlay::focus_search() {
    input->setFocus(Qt::ShortcutFocusReason);
    desktop_platform::activate_overlay(this);
    activation_check->start();
}

void SearchOverlay::show_search() {
    if (auto *modal = QApplication::activeModalWidget()) {
        modal->raise();
        modal->activateWindow();
        return;
    }
    reveal->stop();
    height_animation->stop();
    activation_check->stop();
    translucent_surface = desktop_platform::translucent_windows_supported();
    dismiss_on_deactivate = isVisible() && isActiveWindow();
    progress = 0;
    input->clear();
    results->set_search_active(true);
    position_on_screen();
    progress = desktop_platform::animations_enabled() ? 0 : 1;
    update_surface();
    show();
    if (progress == 0)
        reveal->start();
    focus_search();
}

bool SearchOverlay::event(QEvent *const event) {
    if (event->type() == QEvent::ApplicationPaletteChange || event->type() == QEvent::ApplicationFontChange)
        QTimer::singleShot(0, this, &SearchOverlay::refresh_appearance);
    if (event->type() == QEvent::WindowActivate) {
        dismiss_on_deactivate = true;
        activation_check->stop();
        if (activation_notice) {
            activation_notice = false;
            notice->dismiss();
        }
    } else if (event->type() == QEvent::WindowBlocked && isVisible()) {
        // Qt can clear the active window after a modal closes, even when the dialog was dismissed
        // before receiving focus. Resume the same query after the pending activation events.
        auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
        if (dialog && dialog->parentWidget() && dialog->parentWidget()->window() == this)
            connect(
                dialog, &QDialog::finished, this,
                [this] {
                    if (isVisible() && !QApplication::activeModalWidget() && !QApplication::activePopupWidget() &&
                        (!QApplication::activeWindow() || isActiveWindow()))
                        focus_search();
                },
                Qt::ConnectionType(Qt::QueuedConnection | Qt::SingleShotConnection));
    } else if (event->type() == QEvent::WindowDeactivate && isVisible() && dismiss_on_deactivate) {
        // QWidget::isAncestorOf stops at window boundaries, including child dialogs and menus.
        const auto owned = [this](const QWidget *widget) {
            for (; widget; widget = widget->parentWidget())
                if (widget == this)
                    return true;
            return false;
        };
        if (owned(QApplication::activePopupWidget()) || owned(QApplication::activeModalWidget()))
            return QWidget::event(event);
        // Qt can temporarily clear activeWindow while switching to or closing a child surface.
        QTimer::singleShot(0, this, [this, owned] {
            if (isVisible() && dismiss_on_deactivate && !isActiveWindow() &&
                QGuiApplication::focusWindow() != windowHandle() && !owned(QApplication::activePopupWidget()) &&
                !owned(QApplication::activeModalWidget()) && !owned(QApplication::activeWindow()))
                hide();
        });
    }
    return QWidget::event(event);
}

bool SearchOverlay::eventFilter(QObject *const object, QEvent *const event) {
    if (object == contents && event->type() == QEvent::LayoutRequest)
        update_height();
    return QWidget::eventFilter(object, event);
}

void SearchOverlay::hideEvent(QHideEvent *const event) {
    results->set_search_active(false);
    reveal->stop();
    height_animation->stop();
    activation_check->stop();
    dismiss_on_deactivate = false;
    progress = 1;
    update_surface();
    notice->dismiss();
    activation_notice = false;
    QWidget::hideEvent(event);
}
