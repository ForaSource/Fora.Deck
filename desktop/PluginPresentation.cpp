#include <algorithm>
#include <cmath>
#include <optional>
#include <QAbstractItemView>
#include <QApplication>
#include <QBoxLayout>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QLabel>
#include <QMenu>
#include <QPainter>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopedValueRollback>
#include <QSet>
#include <QTemporaryDir>
#include <QTimer>

#include "appearance.h"
#include "NotificationBanner.h"
#include "PluginPresentation.h"

namespace {
constexpr auto scope_property = "foradeckPluginThemeScope";
constexpr auto root_property = "foradeckPluginThemeRoot";
constexpr auto protected_property = "foradeckPluginProtected";
constexpr auto palette_property = "foradeckPluginPalette";
const QRegularExpression hex_color(QStringLiteral("\\A#[0-9A-Fa-f]{6}\\z"));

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

QColor mix_color(const QColor &first, const QColor &second, const double amount) {
    return QColor::fromRgbF(first.redF() + (second.redF() - first.redF()) * amount,
                            first.greenF() + (second.greenF() - first.greenF()) * amount,
                            first.blueF() + (second.blueF() - first.blueF()) * amount);
}

bool valid_theme_style(const QJsonObject &theme) {
    if (theme.isEmpty() || !only_keys(theme, {"palette", "font"}))
        return false;
    if (theme.contains("palette")) {
        const auto palette = theme.value("palette").toObject();
        const QStringList roles{"background", "surface", "text", "accent", "accentText"};
        if (!only_keys(palette,
                       {"background", "surface", "text", "accent", "accentText", "selectionMarker", "favorite"}))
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
        if (palette.contains("selectionMarker")) {
            const auto marker = palette.value("selectionMarker").toString();
            if (!hex_color.match(marker).hasMatch() || contrast(QColor(marker), accent) < 3)
                return false;
        }
        if (palette.contains("favorite")) {
            const auto value = palette.value("favorite").toString();
            const QColor favorite(value);
            if (!hex_color.match(value).hasMatch() || contrast(favorite, background) < 3 ||
                contrast(favorite, surface) < 3)
                return false;
        }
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

bool valid_icon_colors(const QJsonObject &colors) {
    static const QRegularExpression icon_name(QStringLiteral("\\A[a-z][a-z0-9_]{0,31}\\z"));
    if (colors.isEmpty() || colors.size() > 96)
        return false;
    for (auto iter = colors.constBegin(); iter != colors.constEnd(); ++iter)
        if (!icon_name.match(iter.key()).hasMatch() || !hex_color.match(iter.value().toString()).hasMatch())
            return false;
    return true;
}

bool valid_image_style(const QJsonValue &value, const bool branding) {
    const auto style = value.toObject();
    if (style.isEmpty() || (branding ? !only_keys(style, {"mark", "color", "wordmarkTextColor", "wordmarkDotColor"})
                                     : !only_keys(style, {"color", "selectedColor", "colors"})))
        return false;
    for (auto iter = style.constBegin(); iter != style.constEnd(); ++iter) {
        if (iter.key() == "mark") {
            const auto mark = iter.value().toString();
            if (mark != "fora-deck" && mark != "forasource")
                return false;
        } else if (iter.key() == "colors") {
            if (!valid_icon_colors(iter.value().toObject()))
                return false;
        } else if (!hex_color.match(iter.value().toString()).hasMatch()) {
            return false;
        }
    }
    return true;
}

bool valid_theme(const QJsonObject &theme) {
    if (theme.isEmpty() || !only_keys(theme, {"palette", "font", "surfaces", "icons", "branding"}))
        return false;
    auto defaults = theme;
    const auto surfaces = defaults.take("surfaces");
    const auto icons = defaults.take("icons");
    const auto branding = defaults.take("branding");
    if ((!icons.isUndefined() && !valid_image_style(icons, false)) ||
        (!branding.isUndefined() && !valid_image_style(branding, true)))
        return false;
    if (!defaults.isEmpty() && !valid_theme_style(defaults))
        return false;
    if (surfaces.isUndefined())
        return true;
    const auto overrides = surfaces.toObject();
    if (overrides.isEmpty() || !only_keys(overrides, {"main", "popups", "menus", "tooltips"}))
        return false;
    for (const auto &style : overrides)
        if (!style.isObject() || (!style.toObject().isEmpty() && !valid_theme_style(style.toObject())))
            return false;
    return true;
}

QJsonObject surface_style(const QJsonObject &theme, const QString &surface) {
    auto style = theme;
    style.remove("icons");
    style.remove("branding");
    const auto overrides = style.take("surfaces").toObject().value(surface).toObject();
    for (auto iter = overrides.constBegin(); iter != overrides.constEnd(); ++iter)
        style.insert(iter.key(), iter.value());
    return style;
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
    return widget.property(protected_property).toBool() || qobject_cast<const QFileDialog *>(&widget);
}

bool protected_subtree(const QWidget *widget) {
    while (widget) {
        if (protected_widget(*widget))
            return true;
        widget = widget->parentWidget();
    }
    return false;
}

QString popup_surface(const QWidget &window) {
    if (window.windowType() == Qt::ToolTip)
        return QStringLiteral("tooltips");
    if (window.windowType() == Qt::Popup || qobject_cast<const QMenu *>(&window))
        return QStringLiteral("menus");
    if (qobject_cast<const QDialog *>(&window))
        return QStringLiteral("popups");
    return {};
}

QString theme_style(const QJsonObject &theme, const QString &id, const QString &region, const QString &chevron) {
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
        const auto muted = mix_color(QColor(surface), QColor(foreground), 0.55).name();
        const auto outline = mix_color(QColor(surface), QColor(foreground), 0.30).name();
        // The bundled checkbox glyph is dark. Use the lighter color from the validated accent pair.
        const auto check_fill = luminance(QColor(accent)) >= luminance(QColor(accent_text)) ? accent : accent_text;
        style +=
            QStringLiteral(
                "QWidget%1, QLabel%1[muted=\"true\"], QLabel%1[caption=\"true\"] { color: %2; }\n"
                "QHeaderView%1::section, QHeaderView%1::section:hover "
                "{ background: %3; color: %2; border: none; border-bottom: 1px solid %2; }\n"
                "QHeaderView%1#workspace_report_header::section { border-right: 1px solid %9; }\n"
                "QAbstractItemView%1, QLineEdit%1, QKeySequenceEdit%1, QTextEdit%1, QPlainTextEdit%1 "
                "{ placeholder-text-color: %2; }\n"
                "QAbstractItemView%1 { alternate-background-color: %6; }\n"
                "QWidget%1[card=\"true\"], QWidget%1[panel=\"true\"], QAbstractItemView%1, QLineEdit%1, QComboBox%1, "
                "QAbstractSpinBox%1, QKeySequenceEdit%1, QTextEdit%1, QPlainTextEdit%1, QWidget%1#page_transition, "
                "QScrollArea%1, QWidget%1#settings_categories { background-color: %3; }\n"
                "QScrollArea%1 > QWidget%1, QScrollArea%1 > QWidget%1 > QWidget%1, QScrollArea%1#settings_navigation "
                "{ background-color: transparent; }\n"
                "QPlainTextEdit%1[rounded_surface=\"true\"] { background-color: %6; border: 1px solid %2; }\n"
                "QListWidget%1#plugin_list, QScrollArea%1#plugin_details { background-color: %6; border-color: %9; }\n"
                "QWidget#plugins_page QLabel%1#plugin_icon, QWidget#plugins_page QLabel%1#plugin_trust { "
                "background-color: %6; color: %2; }\n"
                "QWidget#plugins_page QLabel%1#plugin_trust[official=\"true\"] { border-color: %4; color: %5; "
                "background-color: %4; }\n"
                "QAbstractItemView%1::item:hover { background-color: %6; color: %2; }\n"
                "QAbstractItemView%1::item:selected { background-color: %4; color: %5; }\n"
                "QAbstractItemView%1::item:focus { border-color: %4; }\n"
                "QAbstractItemView%1::item:selected:focus { border-color: %5; }\n"
                "QTreeView%1#application_list::item, QListView%1#application_cards::item, "
                "QTreeView%1#search_results::item, QListWidget%1#tag_list::item "
                "{ background: transparent; border-color: transparent; }\n"
                "QListWidget%1#plugin_list::item:hover { background-color: %3; color: %2; }\n"
                "QTreeWidget%1[workspace_table=\"true\"]::item:hover, QListWidget%1[tag_selector=\"true\"]::item:hover "
                "{ background-color: %6; color: %2; }\n"
                "QListWidget%1#plugin_list::item:selected, QTreeWidget%1[workspace_table=\"true\"]::item:selected, "
                "QListWidget%1[tag_selector=\"true\"]::item:selected "
                "{ background-color: %4; color: %5; }\n"
                "QListWidget%1#plugin_list::item:focus, QTreeWidget%1[workspace_table=\"true\"]::item:focus, "
                "QListWidget%1[tag_selector=\"true\"]::item:focus { border-color: %4; }\n"
                "QListWidget%1#plugin_list::item:selected:focus, "
                "QTreeWidget%1[workspace_table=\"true\"]::item:selected:focus, "
                "QListWidget%1[tag_selector=\"true\"]::item:selected:focus { border-color: %5; }\n"
                "QLineEdit%1, QComboBox%1, QAbstractSpinBox%1, QKeySequenceEdit%1, QLabel%1#application_icon_preview, "
                "QPlainTextEdit%1#application_aliases "
                "{ border-color: %2; }\n"
                "QComboBox%1#library_sort { background-color: transparent; border-color: transparent; }\n"
                "QComboBox%1#library_sort:hover, QFrame%1#inspector_location { background-color: %6; }\n"
                "QComboBox%1#library_sort:focus { border-color: %4; }\n"
                "QLabel%1#application_icon_preview { background-color: %3; }\n"
                "QPushButton%1[primary=\"true\"]:enabled { border-color: transparent; }\n"
                "QLineEdit%1:focus, QComboBox%1:focus, QAbstractSpinBox%1:focus, QKeySequenceEdit%1:focus, "
                "QPlainTextEdit%1#application_aliases:focus, QTextEdit%1#inspector_application_path:focus, "
                "QPushButton%1[keyboard_focus=\"true\"]:focus, "
                "QToolButton%1[keyboard_focus=\"true\"]:focus { border-color: %4; }\n"
                "QTabBar%1::tab { background-color: %3; color: %2; }\n"
                "QTabBar%1::tab:hover { background-color: %6; color: %2; }\n"
                "QTabBar%1::tab:selected { background-color: %4; color: %5; border-color: %4; }\n"
                "QTabBar%1::tab:selected:focus { border-color: %5; }\n"
                "QCheckBox%1:focus { border-color: %4; }\n"
                "QCheckBox%1::indicator:unchecked:enabled, QListWidget%1[tag_selector=\"true\"]::indicator:unchecked, "
                "QTreeWidget%1#workspace_capture_tree::indicator:unchecked:enabled "
                "{ background-color: %3; border-color: %2; }\n"
                "QCheckBox%1::indicator:checked:enabled, QListWidget%1[tag_selector=\"true\"]::indicator:checked, "
                "QCheckBox%1::indicator:indeterminate:enabled, "
                "QListWidget%1[tag_selector=\"true\"]::indicator:indeterminate, "
                "QTreeWidget%1#workspace_capture_tree::indicator:checked:enabled "
                "{ background-color: %7; border-color: %4; }\n"
                "QCheckBox%1::indicator:focus { border-color: %4; }\n"
                "QLineEdit%1, QComboBox%1, QAbstractItemView%1, QTextEdit%1, QPlainTextEdit%1 "
                "{ selection-background-color: %4; selection-color: %5; }\n"
                "QPushButton%1, QToolButton%1 { background-color: %3; }\n"
                "QPushButton%1 { border-color: %8; }\n"
                "QPushButton%1:disabled { border-color: %9; }\n"
                "QPushButton%1:hover:enabled, QToolButton%1:hover:enabled { background-color: %6; border-color: %2; }\n"
                "QPushButton%1:pressed:enabled, QToolButton%1:pressed:enabled { border-color: %4; }\n"
                "QPushButton%1[primary=\"true\"], QPushButton%1:checked, QToolButton%1:checked "
                "{ background-color: %4; color: %5; }\n"
                "QPushButton%1[navigation=\"true\"], QPushButton%1[quiet=\"true\"], QPushButton%1[segment=\"true\"], "
                "QLineEdit%1 QToolButton%1, QToolButton%1#notification_dismiss "
                "{ background-color: transparent; border-color: transparent; }\n"
                "QPushButton%1[disclosure=\"true\"] { border-color: transparent; }\n"
                "QPushButton%1[navigation=\"true\"]:hover, QPushButton%1[quiet=\"true\"]:hover, "
                "QPushButton%1[segment=\"true\"]:hover, QToolButton%1#notification_dismiss:hover "
                "{ background-color: %3; }\n"
                "QPushButton%1[navigation=\"true\"]:checked, QPushButton%1[quiet=\"true\"]:checked "
                "{ background-color: %4; color: %5; }\n"
                "QPushButton%1[segment=\"true\"]:checked { background-color: transparent; color: %5; }\n"
                "QPushButton%1[disclosure=\"true\"]:hover:enabled { background-color: %6; border-color: %2; }\n"
                "QPushButton%1[disclosure=\"true\"]:checked, QPushButton%1[disclosure=\"true\"]:pressed:enabled "
                "{ background-color: %4; color: %5; border-color: %4; }\n"
                "QPushButton%1[disclosure=\"true\"]:checked:hover:enabled, "
                "QPushButton%1[disclosure=\"true\"]:checked:pressed:enabled { border-color: %5; }\n"
                "QPushButton%1[primary=\"true\"]:hover:enabled { background-color: %4; border-color: %5; }\n"
                "QPushButton%1:disabled, QToolButton%1:disabled { background-color: %3; }\n"
                "QToolButton%1:disabled { border-color: transparent; }\n"
                "QWidget%1#settings_surface, QStatusBar%1 { background-color: %3; }\n"
                "QSlider%1::groove:horizontal { height: 6px; border: 1px solid %2; border-radius: 3px; "
                "background-color: %3; }\n"
                "QSlider%1#overlay_rows::sub-page:horizontal { background-color: %4; }\n"
                "QSlider%1::handle:horizontal { width: 14px; margin: -5px 0; border-radius: 7px; "
                "border: 2px solid %4; background-color: %4; }\n"
                "QSlider%1::handle:horizontal:hover, QSlider%1::handle:horizontal:focus "
                "{ border-color: %5; }\n"
                "QSlider%1::handle:horizontal:pressed { background-color: %5; }\n"
                "QSlider%1::handle:horizontal:disabled { background-color: %3; border-color: %2; }\n"
                "QProgressBar%1 { background-color: %3; color: %2; border: 1px solid %2; "
                "border-radius: 4px; text-align: center; }\n"
                "QProgressBar%1::chunk { border-radius: 3px; }\n"
                "QProgressBar%1#workspace_progress { background-color: %9; border: none; border-radius: 4px; }\n"
                "QProgressBar%1#workspace_progress::chunk { background-color: %4; border-radius: 4px; }\n"
                "QProgressBar%1#discovery_bar { border: none; }\n"
                "QProgressBar%1#update_progress, QProgressBar%1#tutorial_progress { background-color: %9; border: "
                "none; }\n"
                "QProgressBar%1#discovery_bar::chunk, QProgressBar%1#update_progress::chunk, "
                "QProgressBar%1#tutorial_progress::chunk { background-color: %4; }\n"
                "QFrame%1[segmented=\"true\"] "
                "{ background-color: %6; selection-background-color: %4; selection-color: %5; }\n"
                "QLabel%1[key_hint=\"true\"] { background-color: %6; color: %2; border-color: %2; }\n"
                "QListWidget%1#tag_list, QTextEdit%1#inspector_application_path "
                "{ background-color: transparent; }\n"
                "QScrollBar%1::handle:vertical, QScrollBar%1::handle:horizontal { background-color: %2; }\n"
                "QScrollBar%1::handle:vertical:hover, QScrollBar%1::handle:horizontal:hover, "
                "QScrollBar%1::handle:vertical:pressed, QScrollBar%1::handle:horizontal:pressed "
                "{ background-color: %4; }\n"
                "QFrame%1#notification { background-color: %6; border-color: %2; }\n"
                "QProgressBar%1#notification_progress { background-color: %3; border: none; border-radius: 2px; }\n"
                "QProgressBar%1#notification_progress::chunk { background-color: %4; border-radius: 2px; }\n")
                .arg(scope, foreground, surface, accent, accent_text, background, check_fill, muted, outline);
        const auto pressed = mix_color(QColor(accent), QColor(accent_text), 0.125);
        const auto pressed_fill = contrast(pressed, QColor(accent_text)) >= 4.5 &&
                                          contrast(pressed, QColor(surface)) >= 3 &&
                                          contrast(pressed, QColor(background)) >= 3
                                      ? pressed.name()
                                      : accent;
        const auto progress = mix_color(QColor(surface), QColor(accent), 0.25);
        const auto progress_fill = contrast(progress, QColor(foreground)) >= 4.5 ? progress.name() : background;
        style += QStringLiteral("QPushButton%1[primary=\"true\"]:pressed:enabled "
                                "{ background-color: %2; border-color: %3; }\n"
                                "QPushButton%1:disabled, QToolButton%1:disabled { color: %4; }\n"
                                "QProgressBar%1::chunk { background-color: %5; }\n"
                                "QFrame%1#discovery_panel { background-color: %6; border-color: %7; }\n"
                                "QFrame%1[card=\"true\"] { border-color: %7; }\n"
                                "QFrame%1#inspector_separator, QFrame%1#settings_divider { background-color: %7; }\n")
                     .arg(scope, pressed_fill, accent_text, muted, progress_fill, surface, outline);

        if (!chevron.isEmpty())
            style += QStringLiteral("QComboBox%1::down-arrow { image: url(\"%2\"); }\n").arg(scope, chevron);
        if (region == "shell")
            style += QStringLiteral("QFrame%1#library_workspace { background-color: %2; }\n"
                                    "QSplitter%1#library_splitter { background-color: %3; }\n")
                         .arg(scope, surface, background);
        if (region == "shell" || region == "navigation" || region == "settings" || region == "editors" ||
            region == "main_window" || region == "popups")
            style += QStringLiteral("QWidget%1 { background-color: %2; }\n").arg(root, background);
        if (region == "host_palette")
            style += QStringLiteral("QDialog%1 { background-color: %2; }\n").arg(root, background);
        if (region == "menus")
            style += QStringLiteral("QWidget%1 { background-color: %2; }\n"
                                    "QMenu%3::item:selected:enabled, QAbstractItemView%3::item:selected, "
                                    "QAbstractItemView%3::item:hover { background-color: %4; color: %5; }\n"
                                    "QMenu%3::separator { background-color: %6; }\n")
                         .arg(root, surface, scope, accent, accent_text, foreground);
        if (region == "tooltips")
            style += QStringLiteral("QToolTip%1 { background-color: %2; color: %3; border-color: %3; }\n")
                         .arg(scope, surface, foreground);
        if (region == "details")
            style += QStringLiteral("QScrollArea%1#details { background-color: %2; }\n").arg(root, surface);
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
    QString applied_style;
    bool automatic = false;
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
    QPointer<QWidget> tooltip_owner;
    quint64 next_id = 0;
    bool filtering = false;
    bool refreshing = false;
    std::unique_ptr<QTemporaryDir> theme_assets;

    QString combo_chevron(const QJsonObject &theme) {
        const QColor color(theme.value("palette").toObject().value("text").toString());
        if (!color.isValid())
            return {};
        if (!theme_assets)
            theme_assets = std::make_unique<QTemporaryDir>(QDir::temp().filePath("foradeck-theme-XXXXXX"));
        if (!theme_assets->isValid())
            return {};
        const auto path = theme_assets->filePath(color.name().mid(1) + "-chevron.png");
        if (!QFileInfo::exists(path)) {
            QImage arrow(24, 16, QImage::Format_ARGB32_Premultiplied);
            arrow.fill(Qt::transparent);
            {
                QPainter painter(&arrow);
                painter.setRenderHint(QPainter::Antialiasing);
                painter.setPen(QPen(color, 3.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
                painter.drawPolyline(QPolygonF{QPointF(3, 4), QPointF(12, 12), QPointF(21, 4)});
            }
            if (!arrow.save(path))
                return {};
        }
        // QSS image URLs resolve as local filenames, including under Windows.
        const auto local_path = QDir::fromNativeSeparators(path);
        return local_path.contains('"') || local_path.contains('\n') || local_path.contains('\r') ||
                       local_path.contains(QChar(0x5c))
                   ? QString{}
                   : local_path;
    }

    bool owns(QWidget *widget) const {
        if (protected_subtree(widget))
            return false;
        for (; widget; widget = widget->parentWidget()) {
            const auto scope = scopes.constFind(widget);
            if (scope != scopes.constEnd() && !scope->automatic)
                return true;
        }
        return false;
    }

    QWidget *popup_owner(QWidget *widget) const {
        return widget->windowType() == Qt::ToolTip && tooltip_owner ? tooltip_owner.data() : widget->parentWidget();
    }

    const RegionScope *theme_scope(QWidget *widget) const {
        while (widget) {
            if (protected_widget(*widget))
                break;
            const auto scope = scopes.constFind(widget);
            if (scope != scopes.constEnd())
                return scope->active_theme.isEmpty() ? nullptr : &scope.value();
            if (widget->isWindow())
                break;
            widget = widget->parentWidget();
        }
        return nullptr;
    }

    void update_widget_theme(QWidget *widget) const {
        const auto *scope = theme_scope(widget);
        const auto id = scope ? scope->id : QString{};
        if (widget->property(scope_property).toString() != id)
            widget->setProperty(scope_property, id.isEmpty() ? QVariant{} : QVariant{id});
        const auto palette = scope ? scope->active_theme.value("palette").toObject() : QJsonObject{};
        auto *view = qobject_cast<QAbstractItemView *>(widget);
        if (view || widget->property("appearance_icon").isValid() || widget->property("navigation").toBool() ||
            widget->property("plugin_painted_control").toBool() || widget->objectName() == "file_drop_zone" ||
            widget->objectName() == "inspector_favorite") {
            const auto value = palette.isEmpty() ? QVariant{} : QVariant::fromValue(palette);
            if (widget->property(palette_property) != value) {
                widget->setProperty(palette_property, value);
                (view ? view->viewport() : widget)->update();
            }
        }
        if (auto *button = qobject_cast<QAbstractButton *>(widget);
            button && !widget->property("navigation").toBool()) {
            auto icon_name = widget->property("appearance_icon").toString();
            if (icon_name.isEmpty()) {
                auto *push = qobject_cast<QPushButton *>(button);
                const auto *box = qobject_cast<QDialogButtonBox *>(widget->parentWidget());
                if (push && box && !button->icon().isNull()) {
                    switch (box->standardButton(push)) {
                    case QDialogButtonBox::Save:
                    case QDialogButtonBox::SaveAll:
                        icon_name = QStringLiteral("save");
                        break;
                    case QDialogButtonBox::Cancel:
                    case QDialogButtonBox::Close:
                        icon_name = QStringLiteral("x");
                        break;
                    default:
                        break;
                    }
                }
            }
            if (!icon_name.isEmpty() && !palette.isEmpty()) {
                constexpr auto original_icon = "foradeckOriginalIcon";
                if (!button->property(original_icon).isValid())
                    button->setProperty(original_icon, button->icon());
                const bool primary = button->property("primary").toBool();
                const auto icons = themes.value(chosen_theme).value("icons").toObject();
                QColor color(icons.value("color").toString());
                if (primary || !color.isValid())
                    color = QColor(palette.value(primary ? "accentText" : "text").toString());
                button->setIcon(appearance::icon(icon_name, color));
            } else if (const auto original = button->property("foradeckOriginalIcon"); original.isValid()) {
                button->setIcon(original.value<QIcon>());
                button->setProperty("foradeckOriginalIcon", {});
            }
        }
        if (auto *label = qobject_cast<QLabel *>(widget); label && label->property("accent_icon").isValid()) {
            const auto icon_name = label->property("accent_icon").toString();
            const auto size = label->pixmap().deviceIndependentSize().toSize();
            if (!size.isEmpty()) {
                const QColor accent(palette.value("accent").toString());
                label->setPixmap(
                    appearance::icon(icon_name, accent.isValid() ? accent : qApp->palette().color(QPalette::Link))
                        .pixmap(size));
            }
        }
        if (auto *notice = qobject_cast<NotificationBanner *>(widget))
            notice->set_theme_text(QColor(palette.value("text").toString()));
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

void PluginPresentation::set_main_window(QWidget *window) {
    register_root(window, "main_window");
    refresh_theme(window);
}

void PluginPresentation::apply_palette(QWidget *widget) {
    if (!widget || protected_subtree(widget) || state->scopes.contains(widget))
        return;
    register_root(widget, "host_palette");
    refresh_theme(widget);
}

QPalette PluginPresentation::popup_palette(const QPalette &fallback) const {
    const auto theme = state->themes.value(state->chosen_theme);
    const auto colors = surface_style(theme, "popups").value("palette").toObject();
    if (colors.isEmpty())
        return fallback;
    auto palette = fallback;
    palette.setColor(QPalette::Base, QColor(colors.value("background").toString()));
    if (theme.value("surfaces").toObject().contains("popups"))
        palette.setColor(QPalette::Mid, QColor(colors.value("text").toString()));
    return palette;
}

QColor PluginPresentation::favorite_color() const {
    const auto style = surface_style(state->themes.value(state->chosen_theme), "main");
    return QColor(style.value("palette").toObject().value("favorite").toString());
}

QJsonObject PluginPresentation::image_theme() const {
    const auto theme = state->themes.value(state->chosen_theme);
    return {{"icons", theme.value("icons").toObject()}, {"branding", theme.value("branding").toObject()}};
}

QJsonObject PluginPresentation::widget_palette(const QWidget &widget) {
    return widget.property(palette_property).toJsonObject();
}

QWidget *PluginPresentation::create_panel(const QString &plugin, QWidget *parent) const {
    const auto current = state->panels.constFind(plugin);
    if (current == state->panels.constEnd() || !parent)
        return nullptr;
    const State::Panel panel = *current;
    auto *result = new QWidget(parent);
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
    register_root(widget, region);
    auto &scope = state->scopes[widget];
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
    refresh();
}

void PluginPresentation::register_root(QWidget *widget, const QString &region, const bool automatic) {
    RegionScope scope;
    scope.region = region;
    scope.id = QString::number(++state->next_id);
    scope.automatic = automatic;
    state->scopes.insert(widget, std::move(scope));
    connect(widget, &QObject::destroyed, this, [this, widget] { state->scopes.remove(widget); });
}

void PluginPresentation::watch_popup(QWidget *widget) {
    if (!widget->isWindow())
        return;
    const auto surface = popup_surface(*widget);
    if (surface.isEmpty())
        return;
    if (!state->scopes.contains(widget)) {
        const auto theme = state->themes.value(state->chosen_theme);
        if (!theme.value("surfaces").toObject().contains(surface) || protected_widget(*widget) ||
            !state->owns(state->popup_owner(widget)))
            return;
        register_root(widget, surface, true);
    }
    refresh_theme(widget);
}

bool PluginPresentation::eventFilter(QObject *watched, QEvent *event) {
    auto *widget = qobject_cast<QWidget *>(watched);
    if (!widget)
        return false;
    if (event->type() == QEvent::ToolTip) {
        // Qt can reuse its tooltip window, and on Windows it has no widget parent.
        state->tooltip_owner = widget;
        for (auto *window : QApplication::topLevelWidgets())
            if (window->windowType() == Qt::ToolTip && window->isVisible())
                watch_popup(window);
        // Qt can reset a reused tooltip's stylesheet while delivering the help event.
        if (state->themes.value(state->chosen_theme).value("surfaces").toObject().contains("tooltips"))
            QTimer::singleShot(0, this, [this] {
                for (auto *window : QApplication::topLevelWidgets())
                    if (window->windowType() == Qt::ToolTip && window->isVisible())
                        watch_popup(window);
            });
    }
    if (!state->refreshing && (event->type() == QEvent::Show || event->type() == QEvent::ParentChange))
        watch_popup(widget);
    if (event->type() == QEvent::Polish || event->type() == QEvent::ParentChange)
        state->update_widget_theme(widget);
    return false;
}

void PluginPresentation::refresh_theme(QWidget *widget) {
    const auto entry = state->scopes.find(widget);
    if (entry == state->scopes.end())
        return;
    auto &scope = entry.value();
    const auto selected = state->themes.value(state->chosen_theme);
    auto surface = popup_surface(*widget->window());
    if (scope.region == "quick_search" || widget->window()->objectName() == "search_overlay")
        surface = "popups";
    if (surface.isEmpty())
        surface = "main";

    const bool opted_in = selected.value("surfaces").toObject().contains(surface);
    const bool allowed = !protected_subtree(widget) && (!scope.automatic || state->owns(state->popup_owner(widget)));
    auto theme = allowed && (opted_in || (!scope.automatic && scope.region != "main_window"))
                     ? surface_style(selected, surface)
                     : QJsonObject{};
    if (scope.region == "host_palette")
        theme.remove("font");
    if (scope.region == "main_window" || qobject_cast<QDialog *>(widget)) {
        const auto colors = theme.value("palette").toObject();
        const QColor caption(colors.value("background").toString());
        const auto value = caption.isValid() ? QVariant{caption} : QVariant{};
        if (widget->property("foradeckPluginCaptionColor") != value)
            widget->setProperty("foradeckPluginCaptionColor", value);
    }
    if (scope.active_theme == theme) {
        if (scope.region == "tooltips" && !theme.isEmpty() && widget->styleSheet() != scope.applied_style) {
            widget->setStyleSheet(scope.applied_style);
            widget->adjustSize();
        }
        return;
    }

    if (scope.active_theme.isEmpty())
        scope.original_style = widget->styleSheet();
    scope.active_theme = theme;
    widget->setProperty(root_property, theme.isEmpty() ? QVariant{} : QVariant{true});
    QList<QWidget *> pending{widget};
    while (!pending.isEmpty()) {
        auto *child = pending.takeLast();
        if (child != widget && (child->isWindow() || state->scopes.contains(child) || protected_widget(*child)))
            continue;
        state->update_widget_theme(child);
        pending.append(child->findChildren<QWidget *>(QString{}, Qt::FindDirectChildrenOnly));
    }
    if (theme.isEmpty()) {
        widget->setStyleSheet(scope.original_style);
        scope.original_style.clear();
        scope.applied_style.clear();
    } else {
        scope.applied_style =
            scope.original_style + '\n' + theme_style(theme, scope.id, scope.region, state->combo_chevron(theme));
        widget->setStyleSheet(scope.applied_style);
    }
    if (scope.region == "tooltips")
        widget->adjustSize();
}

void PluginPresentation::refresh() {
    const QScopedValueRollback refreshing(state->refreshing, true);
    const auto theme = state->themes.value(state->chosen_theme);
    if (!theme.isEmpty() && !state->filtering && qApp) {
        qApp->installEventFilter(this);
        state->filtering = true;
    }
    if (theme.contains("surfaces"))
        for (auto *window : QApplication::topLevelWidgets())
            if (window->isVisible())
                watch_popup(window);
    for (auto *widget : state->scopes.keys()) {
        const auto scope = state->scopes.find(widget);
        if (scope == state->scopes.end())
            continue;
        const auto owner = state->chosen_regions.value(scope->region);
        refresh_layout(scope.value(), state->layouts.value(scope->region).value(owner));
        refresh_theme(widget);
    }
    if (theme.isEmpty() && state->filtering && qApp) {
        qApp->removeEventFilter(this);
        state->filtering = false;
    }
}
