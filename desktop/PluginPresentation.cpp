#include <algorithm>
#include <cmath>
#include <optional>
#include <QAbstractItemView>
#include <QApplication>
#include <QBoxLayout>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QLabel>
#include <QMenu>
#include <QPainter>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QSet>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QStyleOptionButton>
#include <QTemporaryDir>
#include <QTimer>
#include <utility>

#include "appearance.h"
#include "NotificationBanner.h"
#include "plugin_background.h"
#include "plugin_page.h"
#include "PluginApi.h"
#include "PluginPresentation.h"
#include "UiHelpers.h"

namespace {
constexpr auto scope_property = "foradeckPluginThemeScope";
constexpr auto root_property = "foradeckPluginThemeRoot";
constexpr auto protected_property = "foradeckPluginProtected";
constexpr auto palette_property = "foradeckPluginPalette";
using foradeck::plugin_api::contrast;
using foradeck::plugin_api::luminance;
using foradeck::plugin_api::region_items;

QJsonObject error(const QString &code) {
    return {{"error", QJsonObject{{"code", code}}}};
}

QColor mix_color(const QColor &first, const QColor &second, const double amount) {
    return QColor::fromRgbF(first.redF() + (second.redF() - first.redF()) * amount,
                            first.greenF() + (second.greenF() - first.greenF()) * amount,
                            first.blueF() + (second.blueF() - first.blueF()) * amount);
}

QJsonObject surface_style(const QJsonObject &theme, const QString &surface, const QString &region = {}) {
    auto style = theme;
    style.remove("icons");
    style.remove("branding");
    style.remove("wallpaper");
    const auto surface_defaults = style.take("surfaces").toObject().value(surface).toObject();
    const auto overrides = style.take("regions").toObject().value(region).toObject();
    // Replace complete role groups to keep contrast checks valid after inheritance.
    for (const auto &group : {surface_defaults, overrides})
        for (auto it = group.constBegin(); it != group.constEnd(); ++it)
            style.insert(it.key(), it.value());
    return style;
}

bool protected_widget(const QWidget &widget) {
    return widget.property(protected_property).toBool() || qobject_cast<const QFileDialog *>(&widget);
}

void refresh_accent_icon(QLabel *label) {
    const auto name = label->property("accent_icon").toString();
    if (name.isEmpty())
        return;
    const auto size = label->pixmap().deviceIndependentSize().toSize();
    if (size.isEmpty())
        return;
    const bool trusted = PluginPresentation::protected_subtree(label);
    const QColor accent(PluginPresentation::widget_palette(*label).value("accent").toString());
    const auto color = !trusted && accent.isValid() ? accent : qApp->palette().color(QPalette::Link);
    const auto state = trusted ? appearance::icon_state::builtin : appearance::icon_state::normal;
    label->setPixmap(appearance::icon(name, color, state).pixmap(size));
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
        const auto muted =
            palette.value("mutedText").toString(mix_color(QColor(surface), QColor(foreground), 0.55).name());
        const auto outline =
            palette.value("outline").toString(mix_color(QColor(surface), QColor(foreground), 0.30).name());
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
                "QScrollArea%1 > QWidget%1, QScrollArea%1 > QWidget%1 > QWidget%1, QScrollArea%1#settings_navigation, "
                "QScrollArea%1#plugin_authoring_content { background-color: transparent; }\n"
                "QPlainTextEdit%1#plugin_mcp_config { border-color: %9; }\n"
                "QPlainTextEdit%1#plugin_mcp_config:focus { border-color: %4; }\n"
                "QPlainTextEdit%1[rounded_surface=\"true\"] { background-color: %6; border: 1px solid %2; }\n"
                "QListWidget%1#plugin_list, QScrollArea%1#plugin_details { background-color: %6; border-color: %9; }\n"
                "QLabel%1[icon_badge=\"true\"], QFrame[card=\"true\"] QLabel%1[icon_badge=\"true\"], "
                "QWidget#plugins_page QLabel%1#plugin_origin { "
                "background-color: %6; color: %2; }\n"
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
                "QCheckBox%1::indicator:unchecked:enabled, QAbstractItemView%1::indicator:unchecked:enabled "
                "{ background-color: %3; border-color: %2; }\n"
                "QCheckBox%1::indicator:checked:enabled, QCheckBox%1::indicator:indeterminate:enabled, "
                "QAbstractItemView%1::indicator:checked:enabled, QAbstractItemView%1::indicator:indeterminate:enabled "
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
                "QPushButton%1[primary=\"true\"]:hover:enabled, "
                "QPushButton%1[primary=\"true\"][keyboard_focus=\"true\"]:focus { background-color: %4; border-color: "
                "%5; }\n"
                "QPushButton%1:disabled, QToolButton%1:disabled { background-color: %3; }\n"
                "QToolButton%1:disabled { border-color: transparent; }\n"
                "QWidget%1#settings_surface, QStatusBar%1 { background-color: %3; }\n"
                "QSlider%1::groove:horizontal { height: 6px; border: 1px solid %2; border-radius: 3px; "
                "background-color: %3; }\n"
                "QSlider%1[settings_slider=\"true\"]::sub-page:horizontal { background-color: %4; }\n"
                "QSlider%1::handle:horizontal { width: 14px; margin: -5px 0; border-radius: 7px; "
                "border: 2px solid %4; background-color: %4; }\n"
                "QSlider%1::handle:horizontal:hover, QSlider%1::handle:horizontal:focus "
                "{ border-color: %5; }\n"
                "QSlider%1::handle:horizontal:pressed { background-color: %5; }\n"
                "QSlider%1::handle:horizontal:disabled { background-color: %3; border-color: %2; }\n"
                "QProgressBar%1 { background-color: %3; color: %2; border: 1px solid %2; "
                "border-radius: 4px; text-align: center; }\n"
                "QProgressBar%1::chunk { border-radius: 3px; }\n"
                "QProgressBar%1#workspace_progress { background: transparent; border: none; }\n"
                "QProgressBar%1#discovery_bar { border: none; }\n"
                "QProgressBar%1#local_model_progress, QProgressBar%1#index_activity_progress, "
                "QProgressBar%1#update_progress, "
                "QProgressBar%1#tutorial_progress { background-color: %9; border: "
                "none; }\n"
                "QProgressBar%1#local_model_progress::chunk, QProgressBar%1#index_activity_progress::chunk, "
                "QProgressBar%1#discovery_bar::chunk, "
                "QProgressBar%1#update_progress::chunk, "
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
        const auto lifted = mix_color(QColor(surface), QColor(foreground), 0.045);
        const auto page_card = contrast(lifted, QColor(foreground)) >= 4.5 ? lifted : QColor(surface);
        const auto page_edge = mix_color(QColor(surface), QColor(foreground), 0.16);
        const auto page_caption = mix_color(QColor(surface), QColor(foreground), 0.73);
        style +=
            QStringLiteral("QFrame%1#plugin_card, QFrame%1#plugin_stat { background-color: %2; border-color: %3; }\n"
                           "QFrame%1#plugin_notice { background-color: %4; border-color: transparent; }\n"
                           "QWidget#plugin_page_body QLabel%1[muted=\"true\"] { color: %5; }\n")
                .arg(scope, page_card.name(), palette.value("outline").toString(page_edge.name()), background,
                     palette.value("mutedText")
                         .toString(contrast(page_caption, page_card) >= 4.5 &&
                                           contrast(page_caption, QColor(background)) >= 4.5
                                       ? page_caption.name()
                                       : foreground));
        const auto pressed_fill = contrast(pressed, QColor(accent_text)) >= 4.5 &&
                                          contrast(pressed, QColor(surface)) >= 3 &&
                                          contrast(pressed, QColor(background)) >= 3
                                      ? pressed.name()
                                      : accent;
        const auto progress = mix_color(QColor(surface), QColor(accent), 0.25);
        const auto progress_fill = contrast(progress, QColor(foreground)) >= 4.5 ? progress.name() : background;
        style += QStringLiteral("QPushButton%1[primary=\"true\"]:pressed:enabled "
                                "{ background-color: %2; border-color: %3; }\n"
                                "QPushButton%1:disabled, QToolButton%1:disabled, QCheckBox%1:disabled, "
                                "QRadioButton%1:disabled, QLineEdit%1:disabled, QComboBox%1:disabled, "
                                "QAbstractSpinBox%1:disabled, QKeySequenceEdit%1:disabled, QTabBar%1::tab:disabled, "
                                "QMenu%1::item:disabled, QAbstractItemView%1::item:disabled { color: %4; }\n"
                                "QProgressBar%1::chunk { background-color: %5; }\n"
                                "QFrame%1#discovery_panel { background-color: %6; border-color: %7; }\n"
                                "QFrame%1[card=\"true\"] { border-color: %7; }\n"
                                "QFrame%1#inspector_separator, QFrame%1#settings_divider { background-color: %7; }\n")
                     .arg(scope, pressed_fill, accent_text, muted, progress_fill, surface, outline);

        if (palette.contains("mutedText"))
            style += QStringLiteral("QLabel%1[muted=\"true\"], QLabel%1[caption=\"true\"] { color: %2; }\n")
                         .arg(scope, muted);
        if (palette.contains("outline"))
            style += QStringLiteral("QLineEdit%1, QComboBox%1, QAbstractSpinBox%1, QPlainTextEdit%1, "
                                    "QTextEdit%1, QPushButton%1:enabled:!hover:!pressed:!checked:!focus "
                                    "{ border-color: %2; }\n")
                         .arg(scope, outline);
        if (palette.contains("focus"))
            style += QStringLiteral("QLineEdit%1:focus, QComboBox%1:focus, QAbstractSpinBox%1:focus, "
                                    "QPlainTextEdit%1:focus, QPlainTextEdit%1#plugin_mcp_config:focus, "
                                    "QTextEdit%1:focus, QCheckBox%1:focus, "
                                    "QPushButton%1:focus:!checked, QToolButton%1:focus "
                                    "{ border-color: %2; }\n")
                         .arg(scope, palette.value("focus").toString());
        if (!chevron.isEmpty())
            style += QStringLiteral("QComboBox%1::down-arrow { image: url(\"%2\"); }\n").arg(scope, chevron);
        if (region == "shell")
            style += QStringLiteral("QFrame%1#library_workspace { background-color: %2; }\n"
                                    "QSplitter%1#library_splitter { background-color: %3; }\n")
                         .arg(scope, surface, background);
        if (region == "quick_search") {
            // This local stylesheet takes precedence over SearchOverlay's transparent window rules.
            // Let the overlay paint the glass and its delegate paint the entire row, including hover.
            style += QStringLiteral("QWidget%1, QLineEdit%2#overlay_search_input, QTreeView%2#search_results, "
                                    "QToolButton%2#quick_options:!hover:!pressed { background-color: transparent; }\n"
                                    "QTreeView%2#search_results::item, QTreeView%2#search_results::item:hover, "
                                    "QTreeView%2#search_results::item:selected "
                                    "{ background: transparent; border: none; padding: 0; }\n")
                         .arg(root, scope);
        } else if (region == "shell" || region == "navigation" || region == "settings" || region == "editors" ||
                   region == "main_window" || region == "popups" || theme.contains("regionBackground"))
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
    const auto corners = theme.value("corners").toObject();
    if (corners.contains("controls"))
        style += QStringLiteral("QPushButton%1, QLineEdit%1, QComboBox%1, QAbstractSpinBox%1, "
                                "QPlainTextEdit%1, QTextEdit%1 { border-radius: %2px; }\n")
                     .arg(scope)
                     .arg(corners.value("controls").toInt());
    if (corners.contains("cards"))
        style += QStringLiteral("QWidget%1[card=\"true\"], QWidget%1[panel=\"true\"] { border-radius: %2px; }\n")
                     .arg(scope)
                     .arg(corners.value("cards").toInt());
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
    QString chevron;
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
        const auto margins = layout.value("margins").toObject();
        box->setContentsMargins(margins.value("left").toInt(defaults.margins.left()),
                                margins.value("top").toInt(defaults.margins.top()),
                                margins.value("right").toInt(defaults.margins.right()),
                                margins.value("bottom").toInt(defaults.margins.bottom()));
    }
    auto order = defaults.order;
    auto custom = layout.value("order").toArray();
    if (scope.region == "navigation" && custom.size() > defaults.order.size()) {
        // Existing themes also list the former Favorites and Scenarios links.
        QJsonArray visible;
        for (const auto &id : custom)
            if (defaults.order.contains(id.toString()))
                visible.append(id);
        custom = visible;
    }
    if (!custom.isEmpty() && custom.size() == defaults.order.size()) {
        order.clear();
        for (const auto &id : custom)
            order.append(id.toString());
    }
    reorder(scope, order);
    if (layout.isEmpty())
        scope.defaults.reset();
}

bool updatable_field(const QString &type, const QString &key) {
    if (type == "card")
        return key == "title" || key == "text" || key == "value" || key == "badge" || key == "enabled";
    if (type == "stat")
        return key == "text" || key == "value";
    if (type == "notice")
        return key == "text";
    if (key == "text")
        return type == "label" || type == "heading" || type == "progress";
    if (key == "value")
        return type == "number" || type == "checkbox" || type == "select" || type == "progress";
    return key == "enabled" && (type == "number" || type == "checkbox" || type == "select" || type == "button");
}

QJsonObject fixed_fields(QJsonObject element) {
    const auto type = element.value("type").toString();
    for (const auto *key : {"title", "text", "value", "badge", "enabled"}) {
        if (!updatable_field(type, key) || !element.contains(key))
            continue;
        // Optional lines need widgets of their own when a card is republished.
        if (type == "card" && QLatin1StringView(key) != "enabled")
            element.insert(key, true);
        else
            element.remove(key);
    }
    return element;
}

bool same_panel_structure(QJsonObject before, QJsonObject after) {
    const auto old_rows = before.take("elements").toArray();
    const auto new_rows = after.take("elements").toArray();
    if (before != after || old_rows.size() != new_rows.size())
        return false;
    for (qsizetype i = 0; i < old_rows.size(); ++i)
        if (fixed_fields(old_rows.at(i).toObject()) != fixed_fields(new_rows.at(i).toObject()))
            return false;
    return true;
}

QJsonObject patched_panel(QJsonObject panel, QJsonObject patch) {
    auto rows = panel.value("elements").toArray();
    if (patch.isEmpty() || patch.size() > rows.size())
        return {};
    for (qsizetype i = 0; i < rows.size(); ++i) {
        auto row = rows.at(i).toObject();
        const auto id = row.value("id").toString();
        if (id.isEmpty() || !patch.contains(id))
            continue;
        const auto fields = patch.take(id).toObject();
        if (fields.isEmpty())
            return {};
        for (auto it = fields.begin(); it != fields.end(); ++it) {
            const auto type = row.value("type").toString();
            if (!updatable_field(type, it.key()) ||
                (type == "card" && it.key() != "enabled" && !row.contains(it.key())))
                return {};
            row.insert(it.key(), it.value());
        }
        rows[i] = row;
    }
    if (!patch.isEmpty())
        return {};
    panel.insert("elements", rows);
    return panel;
}

QString progress_caption(const QJsonObject &row) {
    return row.value("text").toString() + QStringLiteral("  %1%").arg(row.value("value").toInt());
}

template <typename Button> class PanelAction final : public Button {
    const QString caption;

    void update_caption() {
        QStyleOptionButton option;
        this->initStyleOption(&option);
        constexpr auto part =
            std::is_same_v<Button, QCheckBox> ? QStyle::SE_CheckBoxContents : QStyle::SE_PushButtonContents;
        const auto bounds = this->style()->subElementRect(part, &option, this);
        const int icon_width = this->icon().isNull() ? 0 : this->iconSize().width() + 6;
        auto visible =
            this->fontMetrics().elidedText(caption, Qt::ElideRight, std::max(0, bounds.width() - 4 - icon_width));
        this->setToolTip(visible == caption ? QString{} : caption.toHtmlEscaped());
        this->setText(visible.replace('&', "&&"));
    }

protected:
    void resizeEvent(QResizeEvent *event) override {
        Button::resizeEvent(event);
        update_caption();
    }

    void changeEvent(QEvent *event) override {
        Button::changeEvent(event);
        if (event->type() == QEvent::FontChange || event->type() == QEvent::StyleChange)
            update_caption();
    }

public:
    QSize sizeHint() const override {
        auto hint = Button::sizeHint();
        if (this->sizePolicy().horizontalPolicy() != QSizePolicy::Ignored) {
            // A wrapped toolbar must measure the original caption even after a narrow resize.
            const int icon = this->icon().isNull() ? 0 : this->iconSize().width() + 6;
            hint.setWidth(this->fontMetrics().horizontalAdvance(caption) + icon + 36);
        }
        return hint;
    }

    PanelAction(const QString &text, QWidget *parent) : Button(parent), caption(text) {
        this->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        auto initial = caption;
        this->setText(initial.replace('&', "&&"));
    }
};
}

struct PluginPresentation::State {
    struct Panel {
        quint64 revision;
        QJsonObject description;
        QImage icon;
    };

    QHash<QString, QJsonObject> themes;
    QHash<QString, QHash<QString, QJsonObject>> layouts;
    // The empty page ID is reserved for the panel in the plugin's details.
    QMap<QPair<QString, QString>, Panel> panels;
    QHash<QString, QString> chosen_regions;
    QString chosen_theme;
    QString image_owner;
    QImage background_image;
    QHash<QWidget *, RegionScope> scopes;
    QPointer<QWidget> tooltip_owner;
    quint64 next_id = 0;
    bool filtering = false;
    bool refreshing = false;
    std::unique_ptr<QTemporaryDir> theme_assets;
    QSet<QString> chevrons;

    void prune_chevrons() {
        if (chevrons.isEmpty())
            return;
        // A popup can still reference a color that the main window has stopped using.
        auto unused = chevrons;
        for (const auto &scope : std::as_const(scopes))
            unused.remove(scope.chevron);
        for (const auto &path : std::as_const(unused))
            if (QFile::remove(path) || !QFileInfo::exists(path))
                chevrons.remove(path);
    }

    QString combo_chevron(const QJsonObject &theme) {
        const QColor color(theme.value("palette").toObject().value("text").toString());
        if (!color.isValid())
            return {};
        if (!theme_assets)
            theme_assets = std::make_unique<QTemporaryDir>(QDir::temp().filePath("foradeck-theme-XXXXXX"));
        if (!theme_assets->isValid())
            return {};
        const auto path = QDir::fromNativeSeparators(theme_assets->filePath(color.name().mid(1) + "-chevron.png"));
        // QSS image URLs resolve as local filenames, including under Windows.
        if (path.contains('"') || path.contains('\n') || path.contains('\r') || path.contains(QChar(0x5c)))
            return {};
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
        chevrons.insert(path);
        return path;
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
        if (view && view->property("cards").toBool()) {
            const auto radius =
                scope ? scope->active_theme.value("corners").toObject().value("cards").toVariant() : QVariant{};
            if (view->property("foradeckCardRadius") != radius) {
                view->setProperty("foradeckCardRadius", radius);
                view->viewport()->update();
            }
        }
        if (view || widget->property("appearance_icon").isValid() || widget->property("accent_icon").isValid() ||
            widget->property("navigation").toBool() || widget->property("plugin_painted_control").toBool() ||
            widget->objectName() == "file_drop_zone" || widget->objectName() == "inspector_favorite") {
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
        if (auto *label = qobject_cast<QLabel *>(widget))
            refresh_accent_icon(label);
        if (auto *notice = qobject_cast<NotificationBanner *>(widget))
            notice->set_theme_text(QColor(palette.value("text").toString()));
    }
};

PluginPresentation::PluginPresentation(QObject *parent) : QObject(parent), state(std::make_unique<State>()) {
    connect(this, &PluginPresentation::changed, this, &PluginPresentation::background_changed);
}

PluginPresentation::~PluginPresentation() {
    if (state->filtering && qApp)
        qApp->removeEventFilter(this);
    state->chosen_theme.clear();
    state->chosen_regions.clear();
    refresh();
}

QJsonObject PluginPresentation::publish(const QString &plugin, const QString &method, const QJsonObject &params,
                                        const QImage &package_icon) {
    if (plugin.isEmpty())
        return error("invalid_input");
    QJsonObject changes;
    if (method == "ui.publish" || method == "ui.validate") {
        if (params.size() != 1)
            return error("invalid_input");
        changes = params.value("changes").toObject();
    } else if (method == "ui.themes.publish" || method == "ui.panels.publish") {
        const auto key = method == "ui.themes.publish" ? QStringLiteral("theme") : QStringLiteral("panel");
        if (params.size() != 1 || !params.value(key).isObject())
            return error("invalid_input");
        changes = params;
    } else if (method == "ui.pages.publish") {
        if (params.size() != 2 || !params.contains("page"))
            return error("invalid_input");
        changes.insert("pages", QJsonObject{{params.value("id").toString(), params.value("page")}});
    } else if (method == "ui.panels.update" || method == "ui.pages.update") {
        const bool page = method == "ui.pages.update";
        const auto id = page ? params.value("id").toString() : QString{};
        if (params.size() != (page ? 2 : 1) || (page && id.isEmpty()))
            return error("invalid_input");
        const auto current = state->panels.constFind({plugin, id});
        if (current == state->panels.constEnd())
            return error("not_found");
        const auto panel = patched_panel(current->description, params.value("patch").toObject());
        if (panel.isEmpty())
            return error("invalid_input");
        if (page)
            changes.insert("pages", QJsonObject{{id, panel}});
        else
            changes.insert("panel", panel);
    } else if (method == "ui.regions.publishLayout") {
        const auto region = params.value("region").toString();
        if (!region_items().contains(region))
            return error("unknown_region");
        if (params.size() != 2 || !params.value("layout").isObject())
            return error("invalid_input");
        changes.insert("layouts", QJsonObject{{region, params.value("layout")}});
    } else {
        return error("unknown_method");
    }

    // Validate before touching state. A bad panel must not partially replace a theme or layout.
    const auto pages = changes.value("pages").toObject();
    QStringList active_pages;
    if (!pages.isEmpty()) {
        const auto &panels = state->panels;
        for (auto it = panels.upperBound({plugin, {}}); it != panels.end() && it.key().first == plugin; ++it)
            active_pages.append(it.key().second);
    }
    QHash<QString, QImage> page_icons;
    const auto issue = foradeck::plugin_api::validate_ui(changes, active_pages, &page_icons);
    if (!issue.isEmpty())
        return {{"error", issue}};
    if (method == "ui.validate")
        return {{"result", true}};

    bool updated = false;
    const auto apply = [&](QHash<QString, QJsonObject> &providers, const QJsonValue &value) {
        if (value.isNull()) {
            if (providers.remove(plugin))
                updated = true;
        } else if (providers.value(plugin) != value.toObject()) {
            providers.insert(plugin, value.toObject());
            updated = true;
        }
    };
    if (changes.contains("theme"))
        apply(state->themes, changes.value("theme"));
    const auto layouts = changes.value("layouts").toObject();
    for (auto it = layouts.constBegin(); it != layouts.constEnd(); ++it)
        apply(state->layouts[it.key()], it.value());
    // Commit the whole batch before notifying any widget, including live control updates.
    QList<QPair<quint64, QJsonArray>> patches;
    const auto apply_panel = [&](const QString &id, const QJsonValue &value) {
        const auto key = qMakePair(plugin, id);
        if (value.isNull())
            return state->panels.remove(key) > 0;
        auto panel = value.toObject();
        // Keep decoded pixels separate so control patches never reprocess the PNG.
        panel.remove("icon");
        auto current = state->panels.find(key);
        if (current != state->panels.end() && same_panel_structure(current->description, panel)) {
            if (current->description != panel) {
                current->description = panel;
                patches.append({current->revision, panel.value("elements").toArray()});
            }
            if (id.isEmpty() || method == "ui.pages.update")
                return false;
            const auto icon = page_icons.value(id, package_icon);
            if (current->icon == icon)
                return false;
            current->icon = icon;
            return true;
        }
        state->panels.insert(key,
                             {++state->next_id, panel, id.isEmpty() ? QImage{} : page_icons.value(id, package_icon)});
        return true;
    };
    if (changes.contains("panel") && apply_panel({}, changes.value("panel")))
        updated = true;
    bool pages_updated = false;
    for (auto it = pages.begin(); it != pages.end(); ++it)
        if (apply_panel(it.key(), it.value()))
            pages_updated = true;
    for (const auto &[revision, rows] : std::as_const(patches))
        emit panel_updated(revision, rows);
    if (pages_updated)
        emit pages_changed();
    if (updated) {
        refresh();
        emit changed();
    }
    return {{"result", true}};
}

void PluginPresentation::remove(const QString &plugin) {
    if (state->image_owner == plugin)
        set_background_image({}, {});
    bool updated = state->themes.remove(plugin) > 0;
    updated = (state->panels.remove({plugin, {}}) > 0) || updated;
    const auto removed_pages = state->panels.removeIf([&](auto it) { return it.key().first == plugin; });
    if (removed_pages)
        emit pages_changed();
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
    result.removeAll("scenarios");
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

QPalette PluginPresentation::popup_palette(const QPalette &fallback, const QWidget *owner) const {
    // Registered controls already have the effective palette, including any region override.
    const auto colors =
        owner ? widget_palette(*owner)
              : surface_style(state->themes.value(state->chosen_theme), "popups").value("palette").toObject();
    if (colors.isEmpty())
        return fallback;
    auto palette = fallback;
    const QColor base(colors.value("background").toString());
    const QColor text(colors.value("text").toString());
    const QColor outline(colors.value("outline").toString());
    palette.setColor(QPalette::Base, base);
    palette.setColor(QPalette::Text, text);
    palette.setColor(QPalette::Link, QColor(colors.value("accent").toString()));
    palette.setColor(QPalette::Mid, outline.isValid() ? outline : mix_color(base, text, 0.30));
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

bool PluginPresentation::accepts_background(const QString &plugin) const {
    return state->themes.value(plugin).value("wallpaper").toObject().contains("image");
}

void PluginPresentation::set_background_image(const QString &plugin, const QImage &image) {
    state->image_owner = plugin;
    state->background_image = image;
    emit background_changed();
}

bool PluginPresentation::has_background(const QString &region) const {
    if (region != "library" && region != "navigation")
        return false;
    const auto wallpaper = state->themes.value(state->chosen_theme).value("wallpaper").toObject();
    if (wallpaper.isEmpty())
        return false;
    const auto area = wallpaper.value("area").toString("library");
    return (area == "both" || area == region) &&
           (wallpaper.contains("gradient") ||
            (wallpaper.contains("image") && state->image_owner == state->chosen_theme &&
             !state->background_image.isNull()));
}

void PluginPresentation::paint_background(QWidget &target, const QString &region) const {
    if (!has_background(region) || protected_subtree(&target))
        return;
    const auto theme = state->themes.value(state->chosen_theme);
    const auto colors = surface_style(theme, "main", region).value("palette").toObject();
    const auto image = state->image_owner == state->chosen_theme ? state->background_image : QImage{};
    plugin_background::paint(target, theme.value("wallpaper").toObject(), colors, image, region == "navigation");
}

QJsonObject PluginPresentation::widget_palette(const QWidget &widget) {
    return widget.property(palette_property).toJsonObject();
}

bool PluginPresentation::protected_subtree(const QWidget *widget) {
    while (widget) {
        if (protected_widget(*widget))
            return true;
        widget = widget->parentWidget();
    }
    return false;
}

void PluginPresentation::refresh_accent_icons(QWidget *root) {
    for (auto *label : root->findChildren<QLabel *>())
        refresh_accent_icon(label);
}

QMap<QString, PluginPresentation::Page> PluginPresentation::pages() const {
    QMap<QString, Page> result;
    for (auto it = state->panels.constBegin(); it != state->panels.constEnd(); ++it) {
        const auto &[plugin, id] = it.key();
        if (!id.isEmpty()) {
            const auto icon = it->icon.isNull() ? QIcon{} : QIcon(QPixmap::fromImage(it->icon));
            result.insert("plugin:" + plugin + ':' + id,
                          {plugin, id, it->description.value("title").toString(), it->revision, icon});
        }
    }
    return result;
}

QWidget *PluginPresentation::create_panel(const QString &plugin, QWidget *parent, const QString &page) const {
    const auto key = qMakePair(plugin, page);
    const auto current = state->panels.constFind(key);
    if (current == state->panels.constEnd() || !parent)
        return nullptr;
    const State::Panel panel = *current;
    auto *result = new QWidget(parent);
    auto *layout =
        page.isEmpty() ? new QVBoxLayout(result) : plugin_page::body(result, plugin, panel.description, panel.icon);
    auto *content = layout->parentWidget();
    const auto options = panel.description.value("layout").toObject();
    if (page.isEmpty()) {
        auto *title = plugin_page::label(panel.description.value("title").toString(), content);
        title->setProperty("subheading", true);
        layout->addWidget(title);
    }
    const auto is_current = [this, key, revision = panel.revision] {
        const auto entry = state->panels.constFind(key);
        return entry != state->panels.constEnd() && entry->revision == revision;
    };
    connect(this, page.isEmpty() ? &PluginPresentation::changed : &PluginPresentation::pages_changed, result,
            [result, is_current] {
                if (!is_current()) {
                    result->setEnabled(false);
                    result->hide();
                }
            });
    if (!page.isEmpty()) {
        auto *icon = result->findChild<QLabel *>("plugin_page_icon");
        connect(this, &PluginPresentation::pages_changed, icon, [this, key, icon, is_current] {
            if (!is_current())
                return;
            const auto &image = state->panels.constFind(key)->icon;
            icon->setVisible(!image.isNull());
            icon->setPixmap(QIcon(QPixmap::fromImage(image)).pixmap(icon->size(), icon->devicePixelRatioF()));
        });
    }
    const auto send = [this, plugin, page](QJsonObject event) {
        if (!page.isEmpty())
            event.insert("page", page);
        emit interaction(plugin, event);
    };
    result->setObjectName("plugin_panel");
    const auto elements = panel.description.value("elements").toArray();
    QLayout *grid = nullptr;
    ui_helpers::AdaptiveToolbar *buttons = nullptr;
    QString previous;
    for (qsizetype index = 0; index < elements.size(); ++index) {
        const auto element = elements.at(index).toObject();
        const auto caption = element.value("text").toString();
        const auto type = element.value("type").toString();
        if (type != previous) {
            previous = type;
            grid = nullptr;
            buttons = nullptr;
        }
        const auto id = element.value("id").toString();
        const auto button_for = [&](const QString &text, QWidget *owner) {
            auto *button = new PanelAction<QPushButton>(text, owner);
            button->setAccessibleName(text);
            button->setAutoDefault(false);
            connect(button, &QPushButton::clicked, this, [send, id, is_current] {
                if (is_current())
                    send({{"id", id}, {"type", "click"}});
            });
            return button;
        };
        if (type == "card" || type == "stat" || type == "notice") {
            auto *action =
                element.contains("action") ? button_for(element.value("action").toString(), content) : nullptr;
            auto *block = new plugin_page::PageBlock(element, action, content);
            if (type == "notice") {
                layout->addWidget(block);
            } else {
                if (!grid) {
                    grid = plugin_page::grid(options);
                    layout->addLayout(grid);
                }
                grid->addWidget(block);
            }
            connect(this, &PluginPresentation::panel_updated, block,
                    [block, revision = panel.revision, index, is_current](quint64 changed, const QJsonArray &rows) {
                        if (changed == revision && is_current())
                            block->set_fields(rows.at(index).toObject());
                    });
            continue;
        }
        if (type == "label" || type == "heading") {
            auto *label = plugin_page::label(caption, content);
            if (type == "heading")
                label->setProperty("subheading", true);
            if (element.value("muted").toBool())
                label->setProperty("muted", true);
            if (element.value("align") == "right")
                label->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
            else if (element.value("align") == "center")
                label->setAlignment(Qt::AlignCenter);
            layout->addWidget(label);
            connect(this, &PluginPresentation::panel_updated, label,
                    [label, revision = panel.revision, index, is_current](quint64 changed, const QJsonArray &rows) {
                        if (changed == revision && is_current())
                            label->setText(rows.at(index).toObject().value("text").toString());
                    });
            continue;
        }
        if (type == "separator") {
            auto *line = new QFrame(content);
            line->setFrameShape(QFrame::HLine);
            line->setFrameShadow(QFrame::Plain);
            layout->addWidget(line);
            continue;
        }
        const auto initial = element.value("value");
        const auto change = [this, key, id, index, is_current, send](const QJsonValue &selected) {
            if (!is_current())
                return;
            // The management page can rebuild without a new publication. Preserve only this session's UI state.
            auto &description = state->panels[key].description;
            auto rows = description.value("elements").toArray();
            auto updated = rows.at(index).toObject();
            if (updated.value("value") == selected)
                return;
            updated.insert("value", selected);
            rows[index] = updated;
            description.insert("elements", rows);
            send({{"id", id}, {"type", "change"}, {"value", selected}});
        };
        QWidget *control = nullptr;
        QLabel *caption_label = nullptr;
        if (type == "button" || type == "checkbox") {
            if (type == "button") {
                auto *button = button_for(caption, content);
                if (!page.isEmpty())
                    plugin_page::style_button(button, element);
                control = button;
            } else {
                auto *box = new PanelAction<QCheckBox>(caption, content);
                box->setChecked(initial.toBool());
                connect(box, &QCheckBox::clicked, this, [change](bool checked) { change(checked); });
                control = box;
            }
        } else {
            caption_label = plugin_page::label(type == "progress" ? progress_caption(element) : caption, content);
            layout->addWidget(caption_label);
            if (type == "select") {
                auto *combo = new QComboBox(content);
                const auto options = element.value("options").toArray();
                for (const auto &entry : options) {
                    const auto option = entry.toObject();
                    combo->addItem(option.value("text").toString(), option.value("id").toString());
                }
                combo->setCurrentIndex(combo->findData(initial.toString()));
                combo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
                combo->setMinimumContentsLength(4);
                connect(combo, &QComboBox::activated, this,
                        [combo, change](int index) { change(combo->itemData(index).toString()); });
                control = combo;
            } else if (type == "number") {
                auto *number = new QSpinBox(content);
                number->setRange(element.value("min").toInt(), element.value("max").toInt());
                number->setValue(initial.toInt());
                number->setKeyboardTracking(false);
                connect(number, &QSpinBox::valueChanged, this, [change](int next) { change(next); });
                control = number;
            } else {
                auto *progress = new QProgressBar(content);
                progress->setRange(0, 100);
                progress->setValue(initial.toInt());
                progress->setTextVisible(false);
                control = progress;
            }
        }
        control->setAccessibleName(caption);
        control->setEnabled(element.value("enabled").toBool(true));
        if (!page.isEmpty() && type == "button" && options.value("actions") != "stack") {
            if (!buttons) {
                buttons = new ui_helpers::AdaptiveToolbar;
                buttons->setSpacing(layout->spacing());
                layout->addLayout(buttons);
            }
            control->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
            control->setMinimumWidth(1);
            buttons->addWidget(control);
        } else {
            layout->addWidget(control);
        }
        // A live update keeps the widget, focus, scroll position and any in-progress edit intact.
        connect(this, &PluginPresentation::panel_updated, control,
                [=, revision = panel.revision](quint64 changed, const QJsonArray &rows) {
                    if (changed != revision || !is_current())
                        return;
                    const auto row = rows.at(index).toObject();
                    const auto next = row.value("value");
                    const QSignalBlocker block(control);
                    control->setEnabled(row.value("enabled").toBool(true));
                    if (auto *progress = qobject_cast<QProgressBar *>(control)) {
                        caption_label->setText(progress_caption(row));
                        progress->setAccessibleName(row.value("text").toString());
                        progress->setValue(next.toInt());
                    } else if (auto *box = qobject_cast<QCheckBox *>(control)) {
                        box->setChecked(next.toBool());
                    } else if (auto *combo = qobject_cast<QComboBox *>(control)) {
                        combo->setCurrentIndex(combo->findData(next.toString()));
                    } else if (auto *number = qobject_cast<QSpinBox *>(control);
                               number && number->value() != next.toInt()) {
                        number->setValue(next.toInt());
                    }
                });
    }
    if (!page.isEmpty())
        layout->addStretch(1);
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
        auto allowed = region_items().value(region);
        if (region == "navigation") {
            allowed.removeAll("favorites");
            allowed.removeAll("scenarios");
        }
        QSet<QLayoutItem *> seen;
        for (const auto &item : items) {
            if (allowed.contains(item.id) && item.item && box->indexOf(item.item) >= 0 &&
                !scope.items.contains(item.id) && !seen.contains(item.item)) {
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
    connect(widget, &QObject::destroyed, this, [this, widget] {
        state->scopes.remove(widget);
        if (!state->refreshing)
            state->prune_chevrons();
    });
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
                     ? surface_style(selected, surface, scope.region)
                     : QJsonObject{};
    if (allowed && selected.value("regions").toObject().value(scope.region).toObject().contains("palette"))
        theme.insert("regionBackground", true);
    if (scope.region == "host_palette") {
        theme.remove("font");
        theme.remove("corners");
    }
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
    scope.chevron = state->combo_chevron(theme);
    if (theme.isEmpty()) {
        widget->setStyleSheet(scope.original_style);
        scope.original_style.clear();
        scope.applied_style.clear();
    } else {
        scope.applied_style = scope.original_style + '\n' + theme_style(theme, scope.id, scope.region, scope.chevron);
        widget->setStyleSheet(scope.applied_style);
    }
    if (!state->refreshing)
        state->prune_chevrons();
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
    state->prune_chevrons();
    if (theme.isEmpty() && state->filtering && qApp) {
        qApp->removeEventFilter(this);
        state->filtering = false;
    }
}
