#ifndef FORADECK_SEARCH_OVERLAY_H
#define FORADECK_SEARCH_OVERLAY_H

#include <QImage>
#include <QWidget>

#include "ContentIndex.h"

class DesktopService;
class QGraphicsOpacityEffect;
class QLineEdit;
class QAction;
class QToolButton;
class QTimer;
class QVariantAnimation;
class SearchResults;
class NotificationBanner;

class SearchOverlay : public QWidget {
    Q_OBJECT
    DesktopService &service;
    QWidget *contents;
    QLineEdit *input;
    QToolButton *options;
    QAction *scope;
    QAction *attachments;
    SearchResults *results;
    NotificationBanner *notice;
    QGraphicsOpacityEffect *opacity;
    QVariantAnimation *reveal;
    QVariantAnimation *height_animation;
    QTimer *activation_check;
    bool dismiss_on_deactivate = false;
    bool translucent_surface = true;
    QImage backdrop;
    QImage glass_texture;
    bool blurred = false;
#ifdef Q_OS_LINUX
    QRect blur_area;
    int blur_radius = 0;
#endif
    bool activation_notice = false;
    qreal progress = 1;
    qreal surface_height = 0;
    int header_height = 0;
    int inset = 16;
    QRectF surface_rect() const;
    qreal surface_radius() const;
    void update_blur();
    void clear_blur();
    void update_surface();
    void update_height();
    void setup_options(QWidget *sources);
    void refresh_icons();
    void refresh_appearance();
    void position_on_screen();
    void focus_search();

protected:
    void paintEvent(QPaintEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    bool event(QEvent *event) override;
    bool eventFilter(QObject *object, QEvent *event) override;

public:
    explicit SearchOverlay(DesktopService &service, QWidget *parent = nullptr);
    void toggle();
    void show_search();

signals:
    void open_library(const QString &query, const image_sample &sample);
    void open_workspaces();
    void open_monitor();
};

#endif
