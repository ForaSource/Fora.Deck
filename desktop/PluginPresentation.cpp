#include <algorithm>
#include <cmath>
#include <optional>
#include <QApplication>
#include <QBoxLayout>
#include <QEvent>
#include <QHash>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QSet>

#include "PluginPresentation.h"

namespace {
constexpr auto scope_property = "foradeckPluginThemeScope";
constexpr auto root_property = "foradeckPluginThemeRoot";
constexpr auto protected_property = "foradeckPluginProtected";

const QHash<QString, QStringList> &region_items() {
    static const QHash<QString, QStringList> items{
        {"shell", {"search", "pages"}},
        {"navigation", {"library", "favorites", "running", "scenarios", "workspaces", "files"}},
        {"search_bar", {"toolbar", "results", "tools"}},
        {"library", {"toolbar", "progress", "results", "footer"}},
        {"my_files", {"toolbar", "entries"}},
        {"file_workspace", {"toolbar", "results", "footer", "status"}},
        {"details", {"identity", "actions", "metadata"}},
        {"scenarios", {"list", "detail"}},
        {"workspaces", {"list", "actions", "details"}},
        {"quick_search", {"search", "mode", "results", "shortcuts"}},
        {"settings", {"categories", "pages"}},
        {"editors", {"body", "actions"}},
    };
    return items;
}

QJsonObject error(const QString &code) {
    return {{"error", QJsonObject{{"code", code}}}};
}

bool only_keys(const QJsonObject &object, std::initializer_list<QString> allowed) {
    for (auto iter = object.constBegin(); iter != object.constEnd(); ++iter)
        if (std::ranges::find(allowed, iter.key()) == allowed.end())
            return false;
    return true;
}

bool integer_in_range(const QJsonValue &value, const int minimum, const int maximum) {
    if (!value.isDouble())
        return false;
    const auto number = value.toDouble();
    return number >= minimum && number <= maximum && std::trunc(number) == number;
}

bool valid_text(const QJsonValue &value, const qsizetype limit, const bool multiline = false) {
    if (!value.isString())
        return false;
    const auto text = value.toString();
    if (text.size() > limit || text.trimmed().isEmpty() || (multiline && text.count('\n') > 8))
        return false;
    return std::ranges::none_of(text, [multiline](const QChar character) {
        return character.category() == QChar::Other_Format ||
               (character.category() == QChar::Other_Control && !(multiline && character == '\n'));
    });
}

double luminance(const QColor &color) {
    const auto linear = [](const double component) {
        return component <= 0.04045 ? component / 12.92 : std::pow((component + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * linear(color.redF()) + 0.7152 * linear(color.greenF()) + 0.0722 * linear(color.blueF());
}

double contrast(const QColor &first, const QColor &second) {
    const auto first_luminance = luminance(first);
    const auto second_luminance = luminance(second);
    const auto [low, high] = std::minmax(first_luminance, second_luminance);
    return (high + 0.05) / (low + 0.05);
}

bool valid_theme(const QJsonObject &theme) {
    static const QRegularExpression hex_color(QStringLiteral("\\A#[0-9A-Fa-f]{6}\\z"));
    if (theme.isEmpty() || !only_keys(theme, {"palette", "font"}))
        return false;
    if (theme.contains("palette")) {
        const auto palette = theme.value("palette").toObject();
        const QStringList roles{"background", "surface", "text", "accent", "accentText"};
        if (palette.size() != roles.size())
            return false;
        for (const auto &role : roles)
            if (!hex_color.match(palette.value(role).toString()).hasMatch())
                return false;
        const QColor background(palette.value("background").toString());
        const QColor surface(palette.value("surface").toString());
        const QColor text(palette.value("text").toString());
        const QColor accent(palette.value("accent").toString());
        const QColor accent_text(palette.value("accentText").toString());
        if (contrast(text, background) < 4.5 || contrast(text, surface) < 4.5 || contrast(accent, accent_text) < 4.5 ||
            contrast(accent, background) < 3 || contrast(accent, surface) < 3)
            return false;
    }
    if (theme.contains("font")) {
        const auto font = theme.value("font").toObject();
        if (font.isEmpty() || !only_keys(font, {"family", "size"}))
            return false;
        static const QStringList families{"system", "sans-serif", "serif", "monospace"};
        if (font.contains("family") && !families.contains(font.value("family").toString()))
            return false;
        if (font.contains("size") && !integer_in_range(font.value("size"), 12, 22))
            return false;
    }
    return true;
}

bool valid_layout(const QString &region, const QJsonObject &layout) {
    if (layout.isEmpty() || !only_keys(layout, {"spacing", "margin", "order"}))
        return false;
    for (const auto *key : {"spacing", "margin"})
        if (layout.contains(key) && !integer_in_range(layout.value(key), 0, 24))
            return false;
    if (layout.contains("order")) {
        const auto expected = region_items().value(region);
        const auto order = layout.value("order").toArray();
        if (expected.isEmpty() || order.size() != expected.size())
            return false;
        QSet<QString> seen;
        for (const auto &item : order) {
            const auto id = item.toString();
            if (!expected.contains(id) || seen.contains(id))
                return false;
            seen.insert(id);
        }
    }
    return true;
}

bool valid_panel(const QJsonObject &panel) {
    static const QRegularExpression element_id(QStringLiteral("\\A[a-zA-Z0-9][a-zA-Z0-9._-]{0,63}\\z"));
    const auto elements = panel.value("elements").toArray();
    if (!only_keys(panel, {"title", "elements"}) || !valid_text(panel.value("title"), 80) || elements.isEmpty() ||
        elements.size() > 24)
        return false;
    QSet<QString> button_ids;
    for (const auto &value : elements) {
        const auto element = value.toObject();
        const auto type = element.value("type").toString();
        if (type == "label") {
            if (!only_keys(element, {"type", "text"}) || !valid_text(element.value("text"), 500, true))
                return false;
        } else if (type == "button") {
            const auto id = element.value("id").toString();
            if (!only_keys(element, {"type", "text", "id"}) || !valid_text(element.value("text"), 80) ||
                !element_id.match(id).hasMatch() || button_ids.contains(id))
                return false;
            button_ids.insert(id);
        } else {
            return false;
        }
    }
    return true;
}

bool protected_widget(const QWidget &widget) {
    if (widget.property(protected_property).toBool())
        return true;
    const auto *input = qobject_cast<const QLineEdit *>(&widget);
    return input && input->echoMode() != QLineEdit::Normal;
}

bool protected_subtree(const QWidget *widget) {
    while (widget) {
        if (protected_widget(*widget))
            return true;
        if (widget->isWindow())
            break;
        widget = widget->parentWidget();
    }
    return false;
}

QString theme_style(const QJsonObject &theme, const QString &id, const QString &region) {
    const QString scope = QStringLiteral("[foradeckPluginThemeScope=\"%1\"]").arg(id);
    const QString root = scope + QStringLiteral("[foradeckPluginThemeRoot=\"true\"]");
    const auto palette = theme.value("palette").toObject();
    const auto font = theme.value("font").toObject();
    QString style;
    if (!palette.isEmpty()) {
        const auto background = QColor(palette.value("background").toString()).name();
        const auto surface = QColor(palette.value("surface").toString()).name();
        const auto foreground = QColor(palette.value("text").toString()).name();
        const auto accent = QColor(palette.value("accent").toString()).name();
        const auto accent_text = QColor(palette.value("accentText").toString()).name();
        style +=
            QStringLiteral(
                "QWidget%1, QLabel%1[muted=\"true\"] { color: %2; }\n"
                "QHeaderView%1::section, QHeaderView%1::section:hover "
                "{ background: %3; color: %2; border: none; border-bottom: 1px solid %2; }\n"
                "QAbstractItemView%1, QLineEdit%1 { placeholder-text-color: %2; }\n"
                "QWidget%1[card=\"true\"], QWidget%1[panel=\"true\"], QAbstractItemView%1, QLineEdit%1, QComboBox%1, "
                "QSpinBox%1, QTextEdit%1, QPlainTextEdit%1 { background-color: %3; }\n"
                "QLineEdit%1:focus, QComboBox%1:focus, QSpinBox%1:focus, QPushButton%1[keyboard_focus=\"true\"]:focus, "
                "QToolButton%1[keyboard_focus=\"true\"]:focus { border-color: %4; }\n"
                "QLineEdit%1, QComboBox%1, QAbstractItemView%1, QTextEdit%1, QPlainTextEdit%1 "
                "{ selection-background-color: %4; selection-color: %5; }\n"
                "QPushButton%1, QToolButton%1 { background-color: %3; }\n"
                "QPushButton%1[primary=\"true\"], QPushButton%1:checked, QToolButton%1:checked "
                "{ background-color: %4; color: %5; }\n")
                .arg(scope, foreground, surface, accent, accent_text);
        if (region == "shell")
            style +=
                QStringLiteral("QWidget%1 QFrame#library_workspace { background-color: %2; }\n").arg(root, surface);
        if (region != "quick_search")
            style += QStringLiteral("QWidget%1 { background-color: %2; }\n").arg(root, background);
    }
    if (font.contains("family")) {
        const auto family = font.value("family").toString();
        if (family != "system")
            style += QStringLiteral("QWidget%1 { font-family: \"%2\"; }\n").arg(scope, family);
    }
    if (font.contains("size")) {
        const auto size = font.value("size").toInt();
        style += QStringLiteral("QWidget%1 { font-size: %2px; } QLabel%1[heading=\"true\"] { font-size: %3px; }\n")
                     .arg(scope)
                     .arg(size)
                     .arg(size + 2);
    }
    return style;
}

struct BoxDefaults {
    int spacing;
    QMargins margins;
    QStringList order;
};

struct RegionScope {
    QString region;
    QString id;
    QPointer<QBoxLayout> box;
    QHash<QString, QLayoutItem *> items;
    std::optional<BoxDefaults> defaults;
    QJsonObject active_theme;
    QString original_style;
};

QStringList current_order(const RegionScope &scope) {
    QStringList order;
    for (int index = 0; index < scope.box->count(); ++index) {
        const auto id = scope.items.key(scope.box->itemAt(index));
        if (!id.isEmpty())
            order.append(id);
    }
    return order;
}

void reorder(RegionScope &scope, const QStringList &order) {
    const auto existing = current_order(scope);
    if (existing == order || existing.size() != order.size())
        return;
    auto *box = scope.box.data();
    QHash<QString, int> stretches;
    QList<int> positions;
    for (int index = box->count() - 1; index >= 0; --index) {
        const auto id = scope.items.key(box->itemAt(index));
        if (!id.isEmpty()) {
            stretches.insert(id, box->stretch(index));
            positions.prepend(index);
            box->takeAt(index);
        }
    }
    for (qsizetype index = 0; index < order.size(); ++index) {
        const auto &id = order.at(index);
        auto *item = scope.items.value(id);
        const auto position = positions.at(index);
        if (auto *layout = item->layout())
            box->insertLayout(position, layout, stretches.value(id));
        else {
            box->insertItem(position, item);
            box->setStretch(position, stretches.value(id));
        }
    }
}

void refresh_layout(RegionScope &scope, const QJsonObject &layout) {
    auto *box = scope.box.data();
    if (!box || (layout.isEmpty() && !scope.defaults))
        return;
    if (!scope.defaults)
        scope.defaults = BoxDefaults{box->spacing(), box->contentsMargins(), current_order(scope)};
    const auto &defaults = *scope.defaults;
    box->setSpacing(layout.value("spacing").toInt(defaults.spacing));
    if (layout.contains("margin")) {
        const auto margin = layout.value("margin").toInt();
        box->setContentsMargins(margin, margin, margin, margin);
    } else {
        box->setContentsMargins(defaults.margins);
    }
    auto order = defaults.order;
    const auto custom = layout.value("order").toArray();
    if (!custom.isEmpty() && custom.size() == defaults.order.size()) {
        order.clear();
        for (const auto &id : custom)
            order.append(id.toString());
    }
    reorder(scope, order);
    if (layout.isEmpty())
        scope.defaults.reset();
}

QLabel *panel_label(const QString &text, QWidget *parent) {
    auto *label = new QLabel(parent);
    label->setTextFormat(Qt::PlainText);
    label->setTextInteractionFlags(Qt::NoTextInteraction);
    label->setWordWrap(true);
    label->setText(text);
    return label;
}
}

struct PluginPresentation::State {
    struct Panel {
        quint64 revision;
        QJsonObject description;
    };

    QHash<QString, QJsonObject> themes;
    QHash<QString, QHash<QString, QJsonObject>> layouts;
    QHash<QString, Panel> panels;
    QHash<QString, QString> chosen_regions;
    QString chosen_theme;
    QHash<QWidget *, RegionScope> scopes;
    quint64 next_id = 0;
    bool filtering = false;

    QString theme_scope(QWidget *widget) const {
        const auto *requested = widget;
        while (widget) {
            if (protected_widget(*widget))
                break;
            const auto scope = scopes.constFind(widget);
            if (scope != scopes.constEnd()) {
                if (!scope->active_theme.isEmpty() && (scope->region != "shell" || widget == requested))
                    return scope->id;
                break;
            }
            if (widget->isWindow())
                break;
            widget = widget->parentWidget();
        }
        return {};
    }
};

PluginPresentation::PluginPresentation(QObject *parent) : QObject(parent), state(std::make_unique<State>()) {
}

PluginPresentation::~PluginPresentation() {
    if (state->filtering && qApp)
        qApp->removeEventFilter(this);
    state->chosen_theme.clear();
    state->chosen_regions.clear();
    refresh();
}

QJsonObject PluginPresentation::publish(const QString &plugin, const QString &method, const QJsonObject &params) {
    if (plugin.isEmpty())
        return error("invalid_input");
    bool updated = false;
    if (method == "ui.themes.publish") {
        const auto theme = params.value("theme").toObject();
        if (!only_keys(params, {"theme"}) || !valid_theme(theme))
            return error("invalid_input");
        if (state->themes.value(plugin) != theme) {
            state->themes.insert(plugin, theme);
            updated = true;
        }
    } else if (method == "ui.regions.publishLayout") {
        const auto region = params.value("region").toString();
        const auto layout = params.value("layout").toObject();
        if (!region_items().contains(region))
            return error("unknown_region");
        if (!only_keys(params, {"region", "layout"}) || !valid_layout(region, layout))
            return error("invalid_input");
        auto &providers = state->layouts[region];
        if (providers.value(plugin) != layout) {
            providers.insert(plugin, layout);
            updated = true;
        }
    } else if (method == "ui.panels.publish") {
        const auto panel = params.value("panel").toObject();
        if (!only_keys(params, {"panel"}) || !valid_panel(panel))
            return error("invalid_input");
        const auto existing = state->panels.constFind(plugin);
        if (existing == state->panels.cend() || existing->description != panel) {
            state->panels.insert(plugin, {++state->next_id, panel});
            updated = true;
        }
    } else {
        return error("unknown_method");
    }
    if (updated) {
        refresh();
        emit changed();
    }
    return {{"result", true}};
}

void PluginPresentation::remove(const QString &plugin) {
    bool updated = state->themes.remove(plugin) > 0;
    updated = (state->panels.remove(plugin) > 0) || updated;
    for (auto &layouts : state->layouts)
        updated = (layouts.remove(plugin) > 0) || updated;
    if (state->chosen_theme == plugin) {
        state->chosen_theme.clear();
        updated = true;
    }
    const auto removed =
        state->chosen_regions.removeIf([&](QHash<QString, QString>::iterator item) { return item.value() == plugin; });
    if (updated || removed > 0) {
        refresh();
        emit changed();
    }
}

QStringList PluginPresentation::themes() const {
    auto result = state->themes.keys();
    result.sort();
    return result;
}

QStringList PluginPresentation::regions() const {
    auto result = region_items().keys();
    result.sort();
    return result;
}

QStringList PluginPresentation::providers(const QString &region) const {
    auto result = state->layouts.value(region).keys();
    result.sort();
    return result;
}

void PluginPresentation::choose_theme(const QString &plugin) {
    if (state->chosen_theme == plugin)
        return;
    state->chosen_theme = plugin;
    refresh();
    emit changed();
}

void PluginPresentation::choose_region(const QString &region, const QString &plugin) {
    if (!region_items().contains(region) || state->chosen_regions.value(region) == plugin)
        return;
    if (plugin.isEmpty())
        state->chosen_regions.remove(region);
    else
        state->chosen_regions.insert(region, plugin);
    refresh();
    emit changed();
}

QColor PluginPresentation::theme_background(const QColor &fallback) const {
    const auto theme = state->themes.value(state->chosen_theme);
    const QColor background(theme.value("palette").toObject().value("background").toString());
    return background.isValid() ? background : fallback;
}

QWidget *PluginPresentation::create_panel(const QString &plugin, QWidget *parent) const {
    const auto current = state->panels.constFind(plugin);
    if (current == state->panels.constEnd() || !parent)
        return nullptr;
    const State::Panel panel = *current;
    auto *result = new QWidget(parent);
    result->setProperty(protected_property, true);
    auto *layout = new QVBoxLayout(result);
    auto *title = panel_label(panel.description.value("title").toString(), result);
    title->setProperty("subheading", true);
    layout->addWidget(title);
    const auto is_current = [this, plugin, revision = panel.revision] {
        const auto entry = state->panels.constFind(plugin);
        return entry != state->panels.constEnd() && entry->revision == revision;
    };
    connect(this, &PluginPresentation::changed, result, [result, is_current] {
        if (!is_current()) {
            result->setEnabled(false);
            result->hide();
        }
    });
    const auto elements = panel.description.value("elements").toArray();
    for (const auto &value : elements) {
        const auto element = value.toObject();
        const auto caption = element.value("text").toString();
        if (element.value("type").toString() == "label") {
            layout->addWidget(panel_label(caption, result));
        } else {
            auto text = caption;
            text.replace('&', "&&");
            auto *button = new QPushButton(text, result);
            button->setAccessibleName(caption);
            button->setAutoDefault(false);
            layout->addWidget(button);
            connect(button, &QPushButton::clicked, this,
                    [this, plugin, id = element.value("id").toString(), is_current] {
                        if (is_current())
                            emit interaction(plugin, {{"id", id}, {"type", "click"}});
                    });
        }
    }
    return result;
}

void PluginPresentation::apply_region(const QString &region, QWidget *widget, const QList<RegionSlot> &items,
                                      QBoxLayout *box) {
    if (!widget || protected_subtree(widget) || !region_items().contains(region) || state->scopes.contains(widget))
        return;
    if (!box)
        box = qobject_cast<QBoxLayout *>(widget->layout());
    RegionScope scope;
    scope.region = region;
    scope.id = QString::number(++state->next_id);
    const auto *owner = box ? box->parentWidget() : nullptr;
    if (owner == widget || (owner && region == "shell" && widget->isAncestorOf(owner))) {
        scope.box = box;
        const auto allowed = region_items().value(region);
        QSet<QLayoutItem *> seen;
        for (const auto &item : items) {
            if (allowed.contains(item.id) && item.item && !scope.items.contains(item.id) && !seen.contains(item.item)) {
                scope.items.insert(item.id, item.item);
                seen.insert(item.item);
            }
        }
        if (scope.items.size() != allowed.size())
            scope.items.clear();
    }
    state->scopes.insert(widget, std::move(scope));
    connect(widget, &QObject::destroyed, this, [this, widget] { state->scopes.remove(widget); });
    refresh();
}

bool PluginPresentation::eventFilter(QObject *watched, QEvent *event) {
    if (event->type() == QEvent::Polish || event->type() == QEvent::ParentChange) {
        if (auto *widget = qobject_cast<QWidget *>(watched)) {
            const auto id = state->theme_scope(widget);
            if (widget->property(scope_property).toString() != id)
                widget->setProperty(scope_property, id.isEmpty() ? QVariant{} : QVariant{id});
        }
    }
    return false;
}

void PluginPresentation::refresh() {
    const auto theme = state->themes.value(state->chosen_theme);
    if (!theme.isEmpty() && !state->filtering && qApp) {
        qApp->installEventFilter(this);
        state->filtering = true;
    }
    for (auto iter = state->scopes.begin(); iter != state->scopes.end(); ++iter) {
        auto &scope = iter.value();
        const auto owner = state->chosen_regions.value(scope.region);
        refresh_layout(scope, state->layouts.value(scope.region).value(owner));
        if (scope.active_theme == theme)
            continue;

        auto *widget = iter.key();
        if (scope.active_theme.isEmpty())
            scope.original_style = widget->styleSheet();
        scope.active_theme = theme;
        widget->setProperty(root_property, theme.isEmpty() ? QVariant{} : QVariant{true});
        QList<QWidget *> pending{widget};
        while (!pending.isEmpty()) {
            auto *child = pending.takeLast();
            if (child != widget && (child->isWindow() || state->scopes.contains(child) || protected_widget(*child)))
                continue;
            const auto id = state->theme_scope(child);
            child->setProperty(scope_property, id.isEmpty() ? QVariant{} : QVariant{id});
            if (scope.region != "shell")
                pending.append(child->findChildren<QWidget *>(QString{}, Qt::FindDirectChildrenOnly));
        }
        if (theme.isEmpty()) {
            widget->setStyleSheet(scope.original_style);
            scope.original_style.clear();
        } else {
            widget->setStyleSheet(scope.original_style + '\n' + theme_style(theme, scope.id, scope.region));
        }
    }
    if (theme.isEmpty() && state->filtering && qApp) {
        qApp->removeEventFilter(this);
        state->filtering = false;
    }
}
