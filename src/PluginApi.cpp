#include <algorithm>
#include <cmath>
#include <QJsonArray>
#include <QMap>
#include <QRegularExpression>
#include <QSet>

#include "PluginApi.h"
#include "PluginPackage.h"
#include "PluginProtocol.h"

namespace foradeck::plugin_api {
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

namespace {
constexpr int max_elements = 24;
constexpr int max_pages = 8;
constexpr int max_options = 32;
constexpr int max_number = 10000;
constexpr int max_radius = 12;
constexpr int max_gap = 24;
constexpr int max_opacity = 60;
constexpr int max_subtitle = 300;
constexpr int max_badge = 32;
constexpr int max_card_title = 160;
constexpr int max_monogram = 3;
constexpr int max_long_text = 500;
constexpr int max_short_text = 80;
const QMap<QString, QPair<int, int>> page_layout_ranges{{"columns", {1, 4}},
                                                        {"minColumnWidth", {160, 480}},
                                                        {"gap", {4, 32}},
                                                        {"padding", {0, 40}},
                                                        {"maxWidth", {360, 1920}}};
const QStringList page_actions{"row", "stack"};
const QStringList page_tones{"accent", "neutral", "success", "warning"};
const QStringList page_variants{"primary", "secondary", "quiet", "danger"};
const QStringList page_alignments{"left", "center", "right"};
const QStringList page_icons_allowed{"add",      "app",      "calculator", "chevron_left", "chevron_right", "copy",
                                     "database", "download", "edit",       "favorite",     "file",          "folder",
                                     "grid",     "help",     "info",       "keyboard",     "library",       "list",
                                     "play",     "plugin",   "refresh",    "save",         "search",        "settings",
                                     "tag",      "trash",    "warning",    "workspaces"};
const QStringList wallpaper_areas{"library", "navigation", "both"};
const QStringList image_fits{"cover", "contain"};
const QStringList image_positions{"center", "left", "right", "top", "bottom"};
const QStringList gradient_directions{"horizontal", "vertical", "diagonal"};
const QRegularExpression hex_color(QStringLiteral("\\A#[0-9A-Fa-f]{6}\\z"));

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
    return valid_plugin_text(value.toString(), limit, multiline);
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

bool valid_layout(const QString &region, const QJsonObject &layout) {
    if (layout.isEmpty() || !only_keys(layout, {"spacing", "margin", "margins", "order"}))
        return false;
    for (const auto *key : {"spacing", "margin"})
        if (layout.contains(key) && !integer_in_range(layout.value(key), 0, max_gap))
            return false;
    if (layout.contains("margins")) {
        const auto margins = layout.value("margins").toObject();
        if (layout.contains("margin") || margins.isEmpty() || !only_keys(margins, {"left", "top", "right", "bottom"}))
            return false;
        for (const auto &margin : margins)
            if (!integer_in_range(margin, 0, max_gap))
                return false;
    }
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

QJsonObject invalid(const QString &path, const QString &reason, const QString &code = QStringLiteral("invalid_input")) {
    return {{"code", code}, {"path", path}, {"reason", reason}};
}

QJsonObject check_palette(const QJsonObject &palette, const QString &path) {
    if (!only_keys(palette, {"background", "surface", "text", "accent", "accentText", "selectionMarker", "favorite",
                             "mutedText", "outline", "focus"}))
        return invalid(path, "Unknown palette role.");
    for (const auto *key : {"background", "surface", "text", "accent", "accentText"})
        if (!palette.contains(key))
            return invalid(path + '.' + key, "Missing required color.");
    for (auto it = palette.constBegin(); it != palette.constEnd(); ++it)
        if (!hex_color.match(it.value().toString()).hasMatch())
            return invalid(path + '.' + it.key(), "Use a #RRGGBB color.");
    const QColor background(palette.value("background").toString());
    const QColor surface(palette.value("surface").toString());
    const QColor accent(palette.value("accent").toString());
    for (const auto *key : {"text", "mutedText", "accent", "favorite", "outline", "focus"}) {
        if (!palette.contains(key))
            continue;
        const auto text = QLatin1String(key) == "text" || QLatin1String(key) == "mutedText";
        const double minimum = text ? 4.5 : 3.0;
        const QColor color(palette.value(key).toString());
        if (contrast(color, background) < minimum || contrast(color, surface) < minimum)
            return invalid(path + '.' + key,
                           QStringLiteral("Contrast with both background and surface must reach %1:1.").arg(minimum));
    }
    if (contrast(accent, QColor(palette.value("accentText").toString())) < 4.5)
        return invalid(path + ".accentText", "Contrast with accent must reach 4.5:1.");
    if (palette.contains("selectionMarker") &&
        contrast(accent, QColor(palette.value("selectionMarker").toString())) < 3)
        return invalid(path + ".selectionMarker", "Contrast with accent must reach 3:1.");
    return {};
}

QJsonObject check_style(const QJsonObject &style, const QString &path) {
    if (!only_keys(style, {"palette", "font", "corners"}))
        return invalid(path, "Only palette, font and corners can be overridden here.");
    if (style.contains("palette")) {
        const auto problem = check_palette(style.value("palette").toObject(), path + ".palette");
        if (!problem.isEmpty())
            return problem;
    }
    if (style.contains("font")) {
        const auto font = style.value("font").toObject();
        static const QStringList families{"system", "sans-serif", "serif", "monospace"};
        if (font.isEmpty() || !only_keys(font, {"family", "size"}) ||
            (font.contains("family") && !families.contains(font.value("family").toString())) ||
            (font.contains("size") && !integer_in_range(font.value("size"), 12, 22)))
            return invalid(path + ".font", "Choose a supported font family or an integer size of 12 to 22.");
    }
    if (style.contains("corners")) {
        const auto corners = style.value("corners").toObject();
        if (corners.isEmpty() || !only_keys(corners, {"controls", "cards"}))
            return invalid(path + ".corners", "Set controls or cards.");
        for (auto it = corners.begin(); it != corners.end(); ++it)
            if (!integer_in_range(it.value(), 0, max_radius))
                return invalid(path + ".corners." + it.key(), "Use an integer radius of 0 to 12.");
    }
    return {};
}

QJsonObject check_wallpaper(const QJsonObject &wallpaper) {
    if (!only_keys(wallpaper, {"area", "opacity", "image", "gradient"}) ||
        (!wallpaper.contains("image") && !wallpaper.contains("gradient")))
        return invalid("theme.wallpaper", "Provide a local image slot or a gradient.");
    if (wallpaper.contains("area") && !wallpaper_areas.contains(wallpaper.value("area").toString()))
        return invalid("theme.wallpaper.area", "Choose library, navigation or both.");
    if (wallpaper.contains("opacity") && !integer_in_range(wallpaper.value("opacity"), 1, max_opacity))
        return invalid("theme.wallpaper.opacity", "Use an integer percentage from 1 to 60.");
    if (wallpaper.contains("image")) {
        const auto image = wallpaper.value("image").toObject();
        if (!wallpaper.value("image").isObject() || !only_keys(image, {"fit", "position"}) ||
            (image.contains("fit") && !image_fits.contains(image.value("fit").toString())) ||
            (image.contains("position") && !image_positions.contains(image.value("position").toString())))
            return invalid("theme.wallpaper.image", "Only fit and position are allowed. The user chooses the picture.");
    }
    if (wallpaper.contains("gradient")) {
        const auto gradient = wallpaper.value("gradient").toObject();
        if (!only_keys(gradient, {"from", "to", "direction"}) ||
            !hex_color.match(gradient.value("from").toString()).hasMatch() ||
            !hex_color.match(gradient.value("to").toString()).hasMatch() ||
            (gradient.contains("direction") && !gradient_directions.contains(gradient.value("direction").toString())))
            return invalid("theme.wallpaper.gradient",
                           "Use #RRGGBB endpoints and horizontal, vertical or diagonal direction.");
    }
    return {};
}

QJsonObject check_theme(QJsonObject theme) {
    if (theme.isEmpty())
        return invalid("theme", "Provide a nonempty theme object.");
    if (theme.contains("wallpaper")) {
        const auto problem = check_wallpaper(theme.take("wallpaper").toObject());
        if (!problem.isEmpty())
            return problem;
    }
    const auto regions = theme.take("regions");
    const auto surfaces = theme.take("surfaces");
    const auto icons = theme.take("icons");
    const auto branding = theme.take("branding");
    if (!icons.isUndefined() && !valid_image_style(icons, false))
        return invalid("theme.icons", "Use built-in icon names and #RRGGBB colors.");
    if (!branding.isUndefined() && !valid_image_style(branding, true))
        return invalid("theme.branding", "Use a bundled mark and #RRGGBB colors.");
    if (!regions.isUndefined()) {
        const auto entries = regions.toObject();
        if (entries.isEmpty())
            return invalid("theme.regions", "Provide a style for at least one named region.");
        for (auto it = entries.constBegin(); it != entries.constEnd(); ++it) {
            if (!region_items().contains(it.key()))
                return invalid("theme.regions", "Unknown region name.", "unknown_region");
            const auto path = "theme.regions." + it.key();
            const auto style = it.value().toObject();
            if (style.isEmpty())
                return invalid(path, "Provide a nonempty region style.");
            const auto issue = check_style(style, path);
            if (!issue.isEmpty())
                return issue;
        }
    }
    const auto problem = check_style(theme, "theme");
    if (!problem.isEmpty() || surfaces.isUndefined())
        return problem;
    const auto overrides = surfaces.toObject();
    if (overrides.isEmpty() || !only_keys(overrides, {"main", "popups", "menus", "tooltips"}))
        return invalid("theme.surfaces", "Choose main, popups, menus or tooltips.");
    for (auto it = overrides.begin(); it != overrides.end(); ++it) {
        const auto path = "theme.surfaces." + it.key();
        if (!it.value().isObject())
            return invalid(path, "Expected a style object.");
        const auto issue = check_style(it.value().toObject(), path);
        if (!issue.isEmpty())
            return issue;
    }
    return {};
}

bool valid_id(const QString &id) {
    static const QRegularExpression pattern(QStringLiteral("\\A[a-zA-Z0-9][a-zA-Z0-9._-]{0,63}\\z"));
    return pattern.match(id).hasMatch();
}

bool valid_options(const QJsonArray &options, const QString &selected) {
    if (options.isEmpty() || options.size() > max_options)
        return false;
    QSet<QString> ids;
    for (const auto &value : options) {
        const auto option = value.toObject();
        const auto id = option.value("id").toString();
        if (!only_keys(option, {"id", "text"}) || !valid_id(id) || ids.contains(id) ||
            !valid_text(option.value("text"), 80))
            return false;
        ids.insert(id);
    }
    return ids.contains(selected);
}

QString page_item_problem(const QJsonObject &element, const QString &type) {
    const auto tone = element.value("tone").toString();
    if (element.contains("tone") && !page_tones.contains(tone) && !hex_color.match(tone).hasMatch())
        return "Choose accent, neutral, success, warning or a #RRGGBB color.";
    const auto text = element.value("text");
    const auto value = element.value("value");
    if (type == "notice") {
        if (!only_keys(element, {"type", "id", "text", "tone", "icon"}) || !valid_text(text, max_long_text, true))
            return "Use a notice with 1 to 500 characters of text and optional ID, tone and icon.";
        return {};
    }
    if (type == "stat") {
        if (!only_keys(element, {"type", "id", "text", "value", "tone", "icon"}) || !valid_text(text, max_short_text) ||
            !valid_text(value, max_short_text))
            return "Use stat text and value strings of 1 to 80 characters with optional ID, tone and icon.";
        return {};
    }
    if (!only_keys(element, {"type", "id", "title", "text", "value", "valueIcon", "badge", "tone", "icon", "monogram",
                             "action", "enabled"}) ||
        !valid_text(element.value("title"), max_card_title))
        return "Use supported card fields and a title of 1 to 160 characters.";
    if ((!text.isUndefined() && !valid_text(text, max_long_text, true)) ||
        (!value.isUndefined() && !valid_text(value, max_short_text)) ||
        (element.contains("badge") && !valid_text(element.value("badge"), max_badge)))
        return "Check the card text (1 to 500 characters), value (1 to 80) and badge (1 to 32).";
    if (element.contains("monogram") &&
        (element.contains("icon") || !valid_text(element.value("monogram"), max_monogram)))
        return "Choose an icon or a monogram of 1 to 3 characters.";
    if (element.contains("valueIcon") &&
        (value.isUndefined() || !page_icons_allowed.contains(element.value("valueIcon").toString())))
        return "Use valueIcon with a value and a built-in icon from pageLayout.icons.";
    if (element.contains("action") && (!element.contains("id") || !valid_text(element.value("action"), max_short_text)))
        return "A card action requires an ID and a caption of 1 to 80 characters.";
    if (element.contains("enabled") && (!element.contains("action") || !element.value("enabled").isBool()))
        return "Use a boolean enabled field only on cards with an action.";
    return {};
}

QString element_problem(QJsonObject element, QSet<QString> &ids, bool page) {
    const auto type = element.value("type").toString();
    const auto text = element.value("text");
    const auto value = element.value("value");
    if (type == "separator" && element.size() == 1)
        return {};
    const auto id = element.value("id").toString();
    const bool interactive = type == "button" || type == "checkbox" || type == "select" || type == "number";
    if (interactive || element.contains("id")) {
        if (!valid_id(id) || ids.contains(id))
            return "Use a unique element ID of 1 to 64 ASCII characters.";
        ids.insert(id);
    }
    if (page) {
        if ((type == "heading" || type == "label") && element.contains("align") &&
            !page_alignments.contains(element.take("align").toString()))
            return "Choose left, center or right alignment.";
        if (element.contains("icon") && !page_icons_allowed.contains(element.value("icon").toString()))
            return "Choose a built-in icon from pageLayout.icons.";
        if (type == "card" || type == "stat" || type == "notice")
            return page_item_problem(element, type);
        if (type == "button") {
            element.remove("icon");
            if (element.contains("variant") && !page_variants.contains(element.take("variant").toString()))
                return "Choose a primary, secondary, quiet or danger button.";
        }
    }
    if (type == "label" && only_keys(element, {"type", "id", "text", "muted"}) &&
        valid_text(text, max_long_text, true) && (!element.contains("muted") || element.value("muted").isBool()))
        return {};
    if (!valid_text(text, max_short_text))
        return "Use nonempty plain text within the single-line or label limit.";
    if (type == "heading" && only_keys(element, {"type", "id", "text"}))
        return {};
    if (type == "progress" && only_keys(element, {"type", "id", "text", "value"}) && integer_in_range(value, 0, 100))
        return {};
    if (!interactive)
        return "Unsupported element, extra property or invalid value.";
    if (element.contains("enabled") && !element.value("enabled").isBool())
        return "enabled must be a boolean.";
    if (type == "button" && only_keys(element, {"type", "id", "text", "enabled"}))
        return {};
    if (type == "checkbox" && only_keys(element, {"type", "id", "text", "enabled", "value"}) && value.isBool())
        return {};
    if (type == "select" && only_keys(element, {"type", "id", "text", "enabled", "value", "options"})) {
        if (!valid_options(element.value("options").toArray(), value.toString()))
            return "Use 1 to 32 options with distinct IDs and select an existing ID.";
        return {};
    }
    if (type == "number" && only_keys(element, {"type", "id", "text", "enabled", "value", "min", "max"})) {
        const auto low = element.value("min");
        const auto high = element.value("max");
        if (!integer_in_range(low, -max_number, max_number) || !integer_in_range(high, -max_number, max_number) ||
            !integer_in_range(value, low.toInt(), high.toInt()))
            return "Use integers with -10000 <= min <= value <= max <= 10000.";
        return {};
    }
    return "Invalid control properties or value type.";
}

QJsonObject check_panel(const QJsonObject &panel, const QString &path, bool page) {
    if (!only_keys(panel, {"title", "elements"}) || !valid_text(panel.value("title"), 80))
        return invalid(path, "Use title (1 to 80 characters) and elements.");
    const auto elements = panel.value("elements").toArray();
    if (elements.isEmpty() || elements.size() > max_elements)
        return invalid(path + ".elements", "Provide 1 to 24 elements.");
    QSet<QString> ids;
    for (qsizetype index = 0; index < elements.size(); ++index) {
        const auto problem = element_problem(elements.at(index).toObject(), ids, page);
        if (!problem.isEmpty())
            return invalid(path + QStringLiteral(".elements[%1]").arg(index), problem);
    }
    return {};
}

QJsonObject check_page_layout(const QJsonObject &layout, const QString &path) {
    if (layout.isEmpty())
        return invalid(path, "Provide one or more page layout fields.");
    for (auto it = layout.begin(); it != layout.end(); ++it) {
        if (it.key() == "actions") {
            if (!page_actions.contains(it.value().toString()))
                return invalid(path + ".actions", "Choose row or stack.");
            continue;
        }
        const auto range = page_layout_ranges.constFind(it.key());
        if (range == page_layout_ranges.constEnd())
            return invalid(path, "Unknown page layout field.");
        if (!integer_in_range(it.value(), range->first, range->second))
            return invalid(path + "." + it.key(),
                           QStringLiteral("Use an integer from %1 to %2.").arg(range->first).arg(range->second));
    }
    return {};
}

QJsonObject check_pages(const QJsonObject &pages, const QStringList &active_pages, QHash<QString, QImage> *page_icons) {
    if (pages.isEmpty())
        return invalid("pages", "Provide one or more named pages.");
    // A single publication can withdraw all current pages and replace them with new IDs.
    auto published = std::ranges::count_if(active_pages, [&](const QString &id) { return !pages.contains(id); });
    int withdrawn = 0;
    for (auto it = pages.begin(); it != pages.end(); ++it) {
        if (!valid_id(it.key()))
            return invalid("pages", "Use a page ID matching [A-Za-z0-9][A-Za-z0-9._-]{0,63}.");
        if (it.value().isNull()) {
            if (++withdrawn > max_pages)
                return invalid("pages", QStringLiteral("Withdraw at most %1 pages at once.").arg(max_pages));
            continue;
        }
        if (++published > max_pages)
            return invalid("pages", QStringLiteral("Publish at most %1 pages.").arg(max_pages));
        const auto path = "pages." + it.key();
        auto page = it.value().toObject();
        const auto icon = page.take("icon");
        if (!icon.isUndefined()) {
            const auto image = plugin_icon_image(icon.toString());
            if (image.isNull())
                return invalid(path + ".icon",
                               "Use a static data:image/png;base64, icon up to 32 KiB and 256 px per side.");
            if (page_icons)
                page_icons->insert(it.key(), image);
        }
        if (page.contains("subtitle") && !valid_text(page.take("subtitle"), max_subtitle, true))
            return invalid(path + ".subtitle", "Use a subtitle of 1 to 300 characters.");
        if (page.contains("badge") && !valid_text(page.take("badge"), max_badge))
            return invalid(path + ".badge", "Use a badge of 1 to 32 characters.");
        if (page.contains("layout")) {
            const auto issue = check_page_layout(page.take("layout").toObject(), path + ".layout");
            if (!issue.isEmpty())
                return issue;
        }
        const auto issue = check_panel(page, path, true);
        if (!issue.isEmpty())
            return issue;
    }
    return {};
}
}

QJsonObject validate_ui(const QJsonObject &changes, const QStringList &active_pages,
                        QHash<QString, QImage> *page_icons) {
    if (page_icons)
        page_icons->clear();
    if (changes.isEmpty() || !only_keys(changes, {"theme", "panel", "layouts", "pages"}))
        return invalid("changes", "Specify theme, panel, layouts or pages.");
    if (changes.contains("theme") && !changes.value("theme").isNull()) {
        const auto issue = check_theme(changes.value("theme").toObject());
        if (!issue.isEmpty())
            return issue;
    }
    if (changes.contains("layouts")) {
        const auto layouts = changes.value("layouts").toObject();
        if (layouts.isEmpty())
            return invalid("layouts", "Provide one or more named regions.");
        for (auto it = layouts.begin(); it != layouts.end(); ++it) {
            if (!region_items().contains(it.key()))
                return invalid("layouts", "Unknown region name.", "unknown_region");
            if (!it.value().isNull() && !valid_layout(it.key(), it.value().toObject()))
                return invalid("layouts." + it.key(),
                               "Check slot order, spacing and either margin or margins (0 to 24).");
        }
    }
    if (changes.contains("panel") && !changes.value("panel").isNull()) {
        const auto issue = check_panel(changes.value("panel").toObject(), "panel", false);
        if (!issue.isEmpty())
            return issue;
    }
    if (changes.contains("pages"))
        return check_pages(changes.value("pages").toObject(), active_pages, page_icons);
    return {};
}

QJsonObject describe() {
    const QStringList elements{"label", "heading", "separator", "progress", "button", "checkbox", "select", "number"};
    const auto page_elements = elements + QStringList{"card", "stat", "notice"};
    QJsonObject page_layout{{"actions", QJsonArray::fromStringList(page_actions)},
                            {"elements", QJsonArray::fromStringList(page_elements)},
                            {"tones", QJsonArray::fromStringList(page_tones)},
                            {"toneColor", "#RRGGBB"},
                            {"variants", QJsonArray::fromStringList(page_variants)},
                            {"align", QJsonArray::fromStringList(page_alignments)},
                            {"icons", QJsonArray::fromStringList(page_icons_allowed)},
                            {"limits", QJsonObject{{"subtitle", max_subtitle},
                                                   {"badge", max_badge},
                                                   {"cardTitle", max_card_title},
                                                   {"monogram", max_monogram},
                                                   {"text", max_long_text},
                                                   {"value", max_short_text}}}};
    for (auto it = page_layout_ranges.begin(); it != page_layout_ranges.end(); ++it)
        page_layout.insert(it.key(), QJsonArray{it->first, it->second});
    QJsonObject regions;
    const auto &items = region_items();
    for (auto it = items.constBegin(); it != items.constEnd(); ++it)
        regions.insert(it.key(), QJsonArray::fromStringList(it.value()));
    return {{"apiVersion", plugin_api_version},
            {"collections",
             QJsonArray{"catalog.applications", "catalog.tags", "catalog.savedFilters", "workspaces", "scenarios"}},
            {"features", QJsonArray{"count", "query", "applications.favorite", "ui.publish", "ui.validate",
                                    "ui.panels.update", "ui.pages", "ui.pages.icon", "ui.pages.layout", "manifest.icon",
                                    "margins", "corners", "theme.regions", "theme.wallpaper"}},
            {"wallpaper", QJsonObject{{"areas", QJsonArray::fromStringList(wallpaper_areas)},
                                      {"fit", QJsonArray::fromStringList(image_fits)},
                                      {"position", QJsonArray::fromStringList(image_positions)},
                                      {"direction", QJsonArray::fromStringList(gradient_directions)},
                                      {"maxOpacity", max_opacity}}},
            {"regions", regions},
            {"elements", QJsonArray::fromStringList(elements)},
            {"pageLayout", page_layout},
            {"limits", QJsonObject{{"pages", max_pages},
                                   {"iconBytes", plugin_icon_bytes},
                                   {"iconSize", plugin_icon_size},
                                   {"elements", max_elements},
                                   {"options", max_options},
                                   {"numberMagnitude", max_number},
                                   {"cornerRadius", max_radius},
                                   {"spacing", max_gap},
                                   {"margin", max_gap},
                                   {"requestBytes", plugin_protocol::max_request_size},
                                   {"pageSize", 100},
                                   {"query", 128}}}};
}
}
