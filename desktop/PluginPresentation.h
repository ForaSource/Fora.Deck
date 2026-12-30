#ifndef FORADECK_PLUGIN_PRESENTATION_H
#define FORADECK_PLUGIN_PRESENTATION_H

#include <memory>
#include <QColor>
#include <QIcon>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QObject>
#include <QStringList>

class QBoxLayout;
class QLayoutItem;
class QPalette;
class QWidget;

class PluginPresentation final : public QObject {
    Q_OBJECT

    struct State;
    std::unique_ptr<State> state;

    void register_root(QWidget *widget, const QString &region, bool automatic = false);
    void watch_popup(QWidget *widget);
    void refresh_theme(QWidget *widget);
    void refresh();
    bool eventFilter(QObject *watched, QEvent *event) override;

public:
    struct RegionSlot {
        QString id;
        QLayoutItem *item;
    };

    struct Page {
        QString plugin;
        QString id;
        QString title;
        quint64 revision;
        QIcon icon;
    };

    explicit PluginPresentation(QObject *parent = nullptr);
    ~PluginPresentation() override;

    QJsonObject publish(const QString &plugin, const QString &method, const QJsonObject &params,
                        const QImage &package_icon = {});
    void remove(const QString &plugin);
    QStringList themes() const;
    QStringList regions() const;
    QStringList providers(const QString &region) const;
    void choose_theme(const QString &plugin);
    void choose_region(const QString &region, const QString &plugin);
    void set_main_window(QWidget *window);
    void apply_palette(QWidget *widget);
    QPalette popup_palette(const QPalette &fallback, const QWidget *owner = nullptr) const;
    QColor favorite_color() const;
    QJsonObject image_theme() const;
    bool accepts_background(const QString &plugin) const;
    void set_background_image(const QString &plugin, const QImage &image);
    bool has_background(const QString &region) const;
    void paint_background(QWidget &target, const QString &region) const;
    static QJsonObject widget_palette(const QWidget &widget);
    static bool protected_subtree(const QWidget *widget);
    static void refresh_accent_icons(QWidget *root);
    QMap<QString, Page> pages() const;
    QWidget *create_panel(const QString &plugin, QWidget *parent, const QString &page = {}) const;

    // The host chooses each root, box layout and movable item. A null box uses the root layout.
    void apply_region(const QString &region, QWidget *widget, const QList<RegionSlot> &items = {},
                      QBoxLayout *box = nullptr);

signals:
    void changed();
    void pages_changed();
    void panel_updated(quint64 revision, const QJsonArray &elements);
    void background_changed();
    void interaction(const QString &plugin, const QJsonObject &data) const;
};

#endif
