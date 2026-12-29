#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QCursor>
#include <QDialog>
#include <QGraphicsOpacityEffect>
#include <QHBoxLayout>
#include <QHideEvent>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMenu>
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
      service(service), contents(new QWidget(this)), input(new QLineEdit), options(new QToolButton),
      scope(new QAction(this)), attachments(new QAction(this)), results(new SearchResults(service, *input, true)),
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
    input->setPlaceholderText(QCoreApplication::translate("Fora.Deck", "Search"));
    input->installEventFilter(this);
    input->setAccessibleName(
        QCoreApplication::translate("Fora.Deck", "Search applications and files, calculate or enter a path"));
    input->setToolTip(
        QCoreApplication::translate("Fora.Deck", "#tag includes a tag; -#tag excludes it. All conditions apply."));
    input->setClearButtonEnabled(true);
    auto *search_icon = input->addAction(appearance::icon("search"), QLineEdit::LeadingPosition);
    search_icon->setObjectName("overlay_search_icon");
    row->addWidget(input, 1);
    row->addWidget(options);
    layout->addLayout(row);
    auto *mode = new QVBoxLayout;
    auto *sources = file_search_switch(service, contents, results);
    sources->setObjectName("quick_sources");
    mode->addWidget(sources);
    mode->addWidget(file_filter_controls(service, *input, sources, contents, results));
    setup_options(sources);
    layout->addLayout(mode);
    layout->addWidget(results);
    auto *actions = results->action_bar(contents);
    layout->addWidget(actions);
    layout->addWidget(notice);
    contents->installEventFilter(this);
    connect(&service, &DesktopService::message, notice, [this](const QString &message) {
        if (isVisible()) {
            activation_notice = false;
            notice->show_message(message);
        }
    });
    connect(results, &SearchResults::height_changed, this, &SearchOverlay::update_height);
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
    connect(height_animation, &QVariantAnimation::finished, this, [this] {
        resize(width(), qMin(qRound(surface_height) + 16, screen()->availableGeometry().height()));
        update_blur();
    });
    if (auto *presentation = service.findChild<PluginPresentation *>(QString{}, Qt::FindDirectChildrenOnly)) {
        presentation->apply_region("quick_search", contents,
                                   {{"search", row},
                                    {"mode", mode},
                                    {"results", layout->itemAt(layout->indexOf(results))},
                                    {"shortcuts", layout->itemAt(layout->indexOf(actions))}});
        connect(presentation, &PluginPresentation::changed, this, [this] { update_height(); }, Qt::QueuedConnection);
    }
    refresh_appearance();
    hide();
}

void SearchOverlay::setup_options(QWidget *sources) {
    auto *menu = new QMenu(options);
    options->setObjectName("quick_options");
    options->setAccessibleName(QCoreApplication::translate("Fora.Deck", "Search options"));
    options->setToolTip(options->accessibleName());
    options->setCursor(Qt::PointingHandCursor);
    options->setFocusPolicy(Qt::TabFocus);
    options->setPopupMode(QToolButton::InstantPopup);
    options->setMenu(menu);
    auto *open = menu->addAction(QCoreApplication::translate("Fora.Deck", "Open Fora.Deck"));
    open->setObjectName("open_library");
    connect(open, &QAction::triggered, this, [this] {
        // Hiding the overlay clears its sample. Capture both the image and its previous text first.
        const auto query = results->query_without_sample();
        const auto sample = results->current_sample();
        results->apply_quick_mode();
        hide();
        emit open_library(query, sample);
    });
    auto *monitor = menu->addAction(QCoreApplication::translate("SystemMonitor", "Running"));
    monitor->setObjectName("overlay_monitor");
    connect(monitor, &QAction::triggered, this, [this] {
        hide();
        emit open_monitor();
    });

    menu->addSeparator();
    sources->hide();
    scope->setObjectName("quick_scope");
    scope->setText(QCoreApplication::translate("Fora.Deck", "Search scope and filters"));
    scope->setCheckable(true);
    menu->addAction(scope);
    connect(scope, &QAction::toggled, sources, &QWidget::setVisible);
    if (auto *sample = input->findChild<QAction *>("search_by_image")) {
        menu->addAction(sample);
        // A selected image is the query. Keep its removal control next to the caret.
        connect(results, &SearchResults::sample_changed, this, [this, sample] {
            if (results->has_sample() && !input->actions().contains(sample))
                input->addAction(sample, QLineEdit::TrailingPosition);
            else if (!results->has_sample())
                input->removeAction(sample);
        });
    }

    // Keep an explicit scope discoverable after the user folds the controls away.
    const auto refresh_scope = [this, sources] {
        const bool restricted = service.files->is_enabled() && !results->mixed_search() && !scope->isChecked();
        const auto label = !restricted ? QString{}
                           : results->files_only()
                               ? sources->findChild<QComboBox *>("file_search_target")->currentText()
                               : QCoreApplication::translate("Fora.Deck", "Applications");
        const auto hint = restricted ? scope->text() + " · " + label : options->accessibleName();
        options->setToolTip(hint);
        options->setAccessibleDescription(hint);
        options->setIcon(appearance::icon(restricted ? "filter" : "more"));
    };
    connect(scope, &QAction::toggled, this, refresh_scope);
    connect(results, &SearchResults::mode_changed, this, refresh_scope);
    connect(&service, &DesktopService::appearance_changed, this, refresh_scope);
    connect(&service, &DesktopService::theme_images_changed, this, refresh_scope);
    refresh_scope();

    attachments->setObjectName("open_attachments");
    menu->addAction(attachments);
    connect(attachments, &QAction::triggered, this, [this] { service.attachments->show(this); });
    auto *clear = menu->addAction(QCoreApplication::translate("Fora.Deck", "Clear recent"));
    clear->setObjectName("clear_recent");
    connect(clear, &QAction::triggered, this, [this] { service.clear_recent(); });
    const auto refresh = [this, clear] {
        const auto count = service.attachments->size();
        attachments->setText(QCoreApplication::translate("Fora.Deck", "Attachments · %1").arg(count));
        const bool available = !service.profile_busy() && !service.restart_required();
        attachments->setEnabled(available);
        clear->setEnabled(available);
        clear->setVisible(results->showing_recent() && results->result_count() > 0);
    };
    connect(service.attachments, &AttachmentSet::changed, this, refresh);
    connect(&service, &DesktopService::profile_state_changed, this, refresh);
    connect(results, &SearchResults::height_changed, this, refresh);
    connect(menu, &QMenu::aboutToShow, this, [this, refresh] {
        show_shortcuts(false);
        refresh();
    });
    refresh();
}

void SearchOverlay::show_shortcuts(bool enabled) {
    if (results->property("show_shortcuts").toBool() == enabled)
        return;
    results->setProperty("show_shortcuts", enabled);
    results->viewport()->update();
}

void SearchOverlay::refresh_appearance() {
    setWindowIcon(QGuiApplication::windowIcon());
    notice->refresh_appearance();
    input->findChild<QAction *>("overlay_search_icon")->setIcon(appearance::icon("search"));
    const auto available = screen()->availableGeometry();
    const bool compact = available.height() < appearance::scaled(service.settings, 400);
    inset = 8 + appearance::scaled(service.settings, compact ? 6 : 12);
    header_height = appearance::scaled(service.settings, compact ? 38 : 54);
    input->setFixedHeight(header_height);
    const auto size = appearance::scaled(service.settings, 40);
    const auto icon_size = appearance::scaled(service.settings, 22);
    options->setFixedSize(size, size);
    options->setIconSize(QSize(icon_size, icon_size));
    for (auto *control : input->findChildren<QAbstractButton *>())
        control->setIconSize(options->iconSize());
    auto font = input->font();
    font.setPixelSize(appearance::scaled(service.settings, 20));
    input->setFont(font);
    setStyleSheet(
        QStringLiteral("QWidget#search_overlay, QWidget#overlay_contents { background: transparent; }"
                       "QLineEdit#overlay_search_input { background: transparent; border: none; padding: 0 8px; "
                       "min-height: %1px; max-height: %1px; font-size: %3px; }"
                       "QToolButton#quick_options::menu-indicator { image: none; width: 0; }"
                       "QAbstractItemView#search_results { background: transparent; border: none; }"
                       "QToolButton { border: 2px solid transparent; border-radius: 8px; background: transparent; }"
                       "QToolButton[keyboard_focus=\"true\"]:focus { border-color: %2; }"
                       "QToolButton:hover { background: rgba(135,140,150,35); }")
            .arg(header_height)
            .arg(palette().color(QPalette::Link).name())
            .arg(appearance::scaled(service.settings, 20)));
    clear_blur();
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
        clear_blur();
        height_animation->setStartValue(surface_height);
        height_animation->setEndValue(target);
        height_animation->start();
    } else {
        surface_height = target;
        update_surface();
    }
}

QRectF SearchOverlay::surface_rect() const {
    return {8, 8 - 4 * (1 - progress), qreal(width() - 16), surface_height};
}

qreal SearchOverlay::surface_radius() const {
    return qMin(qreal(appearance::scaled(service.settings, 22)), surface_height / 2);
}

void SearchOverlay::clear_blur() {
    if (blurred)
        desktop_platform::set_search_blur(this, {}, 0, false);
    blurred = false;
    blur_area = {};
}

void SearchOverlay::update_blur() {
    // Compositors update the native blur region synchronously. Never resize it on every animation frame.
    if (!isVisible() || !translucent_surface || progress < 1 ||
        height_animation->state() == QAbstractAnimation::Running)
        return;
    const auto area = surface_rect().toRect();
    const auto radius = qRound(surface_radius());
    if (area == blur_area && radius == blur_radius)
        return;
    if (blurred)
        clear_blur();
    blur_area = area;
    blur_radius = radius;
    blurred = desktop_platform::set_search_blur(this, area, radius, true);
    update();
}

void SearchOverlay::update_surface() {
    const auto surface = surface_rect();
    const auto radius = surface_radius();
    // Without an X11 compositor, alpha pixels outside the panel are displayed as black.
    QPainterPath clip;
    clip.addRoundedRect(surface, radius, radius);
    if (!translucent_surface)
        setMask(QRegion(clip.toFillPolygon().toPolygon()));
    else if (!mask().isEmpty())
        clearMask();
    if (progress < 1 || surface_height < contents->height() + (inset - 8) * 2)
        contents->setMask(QRegion(clip.translated(-inset, -inset).toFillPolygon().toPolygon()));
    else
        contents->clearMask();
    const auto time = reveal->state() == QAbstractAnimation::Running ? reveal->currentTime() / 200.0 : 1.0;
    opacity->setOpacity(qBound(0.0, (time - 0.12) / 0.7, 1.0));
    update_blur();
    update();
}

void SearchOverlay::paintEvent(QPaintEvent *) {
    QPainter painter(this);
    painter.setRenderHint(QPainter::Antialiasing);
    painter.setOpacity(progress);
    const auto surface = surface_rect();
    const auto radius = surface_radius();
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
    surface_color.setAlpha(blurred ? (dark ? 176 : 204) : 255);
    painter.setBrush(surface_color);
    const auto border_color = colors.color(QPalette::Mid);
    painter.setPen(QPen(border_color, 1));
    painter.drawRoundedRect(surface, radius, radius);
    if (blurred) {
        // Keep the glints at the rim, clear of text and icons.
        QLinearGradient rim(surface.topLeft(), surface.bottomRight());
        auto reflection = colors.color(QPalette::Link);
        reflection.setAlpha(132);
        const QColor glint(255, 255, 255, dark ? 192 : 238);
        rim.setColorAt(0, glint);
        rim.setColorAt(0.09, reflection);
        rim.setColorAt(0.30, QColor(255, 255, 255, 25));
        rim.setColorAt(0.71, QColor(255, 255, 255, 48));
        rim.setColorAt(1, glint);
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(QBrush(rim), 1.3));
        painter.drawRoundedRect(surface.adjusted(0.75, 0.75, -0.75, -0.75), radius - 0.75, radius - 0.75);
    }
    if (results->isVisible() && progress == 1) {
        painter.setPen(border_color);
        const auto separator_y = input->mapTo(this, QPoint(0, header_height + 2)).y();
        painter.drawLine(QPointF(surface.left() + 1, separator_y), QPointF(surface.right() - 1, separator_y));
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
    // A second --overlay invocation can arrive while the current search is still visible.
    results->set_search_active(false);
    scope->setChecked(false);
    input->clear();
    results->set_search_active(true);
    position_on_screen();
    progress = desktop_platform::animations_enabled() ? 0 : 1;
    update_surface();
    show();
    update_blur();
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
        show_shortcuts(false);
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
    if (object == input) {
        if (event->type() == QEvent::KeyPress || event->type() == QEvent::KeyRelease) {
            const auto *key = static_cast<QKeyEvent *>(event);
            if (key->key() == Qt::Key_Alt && !key->isAutoRepeat())
                show_shortcuts(event->type() == QEvent::KeyPress);
        } else if (event->type() == QEvent::FocusOut) {
            show_shortcuts(false);
        }
    }
    if (object == contents && event->type() == QEvent::LayoutRequest)
        update_height();
    return QWidget::eventFilter(object, event);
}

void SearchOverlay::hideEvent(QHideEvent *const event) {
    show_shortcuts(false);
    clear_blur();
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
