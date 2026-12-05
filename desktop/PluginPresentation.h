#ifndef FORADECK_PLUGIN_PRESENTATION_H
#define FORADECK_PLUGIN_PRESENTATION_H

#include <memory>
#include <QColor>
#include <QJsonObject>
#include <QObject>
#include <QStringList>

class QBoxLayout;
class QLayoutItem;
class QWidget;

class PluginPresentation final : public QObject {
    Q_OBJECT

    struct State;
    std::unique_ptr<State> state;

    void refresh();
    bool eventFilter(QObject *watched, QEvent *event) override;

public:
    struct RegionSlot {
        QString id;
        QLayoutItem *item;
    };

    explicit PluginPresentation(QObject *parent = nullptr);
    ~PluginPresentation() override;

    QJsonObject publish(const QString &plugin, const QString &method, const QJsonObject &params);
    void remove(const QString &plugin);
    QStringList themes() const;
    QStringList regions() const;
    QStringList providers(const QString &region) const;
    void choose_theme(const QString &plugin);
    void choose_region(const QString &region, const QString &plugin);
    QColor theme_background(const QColor &fallback) const;
    QWidget *create_panel(const QString &plugin, QWidget *parent) const;

    // The host chooses each root, box layout and movable item. A null box uses the root layout.
    void apply_region(const QString &region, QWidget *widget, const QList<RegionSlot> &items = {},
                      QBoxLayout *box = nullptr);

signals:
    void changed();
    void interaction(const QString &plugin, const QJsonObject &data) const;
};

#endif
