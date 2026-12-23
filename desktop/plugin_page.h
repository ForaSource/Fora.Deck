#ifndef FORADECK_PLUGIN_PAGE_H
#define FORADECK_PLUGIN_PAGE_H

#include <QFrame>
#include <QJsonObject>

class QLabel;
class QPushButton;
class QVBoxLayout;

namespace plugin_page {
QLabel *label(const QString &text, QWidget *parent);
QVBoxLayout *body(QWidget *page, const QString &owner, const QJsonObject &description, const QImage &icon);
QLayout *grid(const QJsonObject &layout);
void style_button(QPushButton *button, const QJsonObject &element);

class PageBlock final : public QFrame {
    QLabel *title = nullptr;
    QLabel *description = nullptr;
    QLabel *value = nullptr;
    QLabel *badge = nullptr;
    QPushButton *action;

public:
    PageBlock(const QJsonObject &element, QPushButton *action, QWidget *parent);
    void set_fields(const QJsonObject &element);
};
}

#endif
