#ifndef FORADECK_SEARCH_OVERLAY_H
#define FORADECK_SEARCH_OVERLAY_H

#include <QWidget>

#include "ContentIndex.h"

class DesktopService;
class QGraphicsOpacityEffect;
class QLineEdit;
class QLabel;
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
    QLabel *shortcut_hint;
    QToolButton *open_button;
    SearchResults *results;
    NotificationBanner *notice;
    QGraphicsOpacityEffect *opacity;
    QVariantAnimation *reveal;
    QVariantAnimation *height_animation;
    QTimer *activation_check;
    bool dismiss_on_deactivate = false;
    bool translucent_surface = true;
    bool activation_notice = false;
    qreal progress = 1;
    qreal surface_height = 0;
    int header_height = 0;
    int inset = 16;
    void update_surface();
    void update_height();
    void refresh_attachments();
    void refresh_shortcuts();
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
