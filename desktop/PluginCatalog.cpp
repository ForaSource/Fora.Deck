#include <algorithm>
#include <cmath>
#include <exception>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QMessageAuthenticationCode>
#include <QPushButton>
#include <QUuid>
#include <QVBoxLayout>
#include <tuple>
#include <variant>

#include "ai_review.h"
#include "DesktopService.h"
#include "Manager.h"
#include "PluginCatalog.h"
#include "PluginProtocol.h"
#include "SearchQuery.h"

namespace {
using namespace Qt::Literals::StringLiterals;

enum class collection { applications, tags, filters, workspaces, scenarios };
enum class action { list, count, get, create, update, remove };
using record = std::variant<std::monostate, app_record, QString, saved_filter, workspace_record, scenario_record>;

struct api_error : std::exception {
    const char *code;
    explicit api_error(const char *code) : code(code) {}
};

struct proposal_target {
    QString id;
    QString revision;
};

const QString collection_names[]{"catalog.applications", "catalog.tags", "catalog.savedFilters", "workspaces",
                                 "scenarios"};

const QString &collection_name(const collection kind) {
    return collection_names[static_cast<int>(kind)];
}

QJsonObject error(const char *code) {
    return {{"error", QJsonObject{{"code", QString::fromLatin1(code)}}}};
}

QJsonObject result(const QJsonValue &value) {
    return {{"result", value}};
}

QJsonObject outcome(const QString &status) {
    return result(QJsonObject{{"status", status}});
}

std::pair<collection, action> parse_method(const QString &method) {
    const auto separator = method.lastIndexOf('.');
    const auto name = method.left(separator);
    const auto found = std::ranges::find(collection_names, name);
    if (separator < 0 || found == std::end(collection_names))
        throw api_error("unknown_method");
    const QString actions[]{"list", "count", "get", "proposeCreate", "proposeUpdate", "proposeRemove"};
    const auto operation = std::ranges::find(actions, method.mid(separator + 1));
    if (operation == std::end(actions))
        throw api_error("unknown_method");
    return {static_cast<collection>(found - collection_names), static_cast<action>(operation - actions)};
}

void check_keys(const QJsonObject &object, const std::initializer_list<QLatin1StringView> allowed) {
    for (auto it = object.begin(); it != object.end(); ++it)
        if (std::ranges::none_of(allowed, [&](const auto name) { return it.key() == name; }))
            throw api_error("invalid_input");
}

QJsonObject object_value(const QJsonValue &value) {
    if (!value.isObject())
        throw api_error("invalid_input");
    return value.toObject();
}

QString string_value(const QJsonValue &value, const qsizetype limit = catalog_limits::text_length) {
    auto text = value.toString();
    if (!value.isString() || text.size() > limit || text.contains(QChar::Null))
        throw api_error("invalid_input");
    return text;
}

qint64 numeric_id(const QString &id) {
    bool valid = false;
    const auto number = id.toLongLong(&valid);
    if (!valid || number <= 0 || QString::number(number) != id)
        throw api_error("invalid_input");
    return number;
}

QString input_id(const collection kind, const QJsonValue &value) {
    auto id = string_value(value, 64);
    if (kind == collection::tags) {
        if (!valid_tag_name(id))
            throw api_error("invalid_input");
    } else {
        numeric_id(id);
    }
    return id;
}

proposal_target target_value(const collection kind, const QJsonValue &value) {
    if (!value.isObject())
        return {input_id(kind, value), {}};
    const auto object = value.toObject();
    check_keys(object, {"id"_L1, "revision"_L1});
    return {input_id(kind, object.value("id")),
            object.contains("revision") ? string_value(object.value("revision"), 128) : QString{}};
}

int int_value(const QJsonValue &value, const int minimum, const int maximum) {
    const auto result = value.toInt(minimum - 1);
    if (result < minimum || result > maximum)
        throw api_error("invalid_input");
    return result;
}

double fraction_value(const QJsonValue &value) {
    const auto result = value.toDouble(-1);
    if (!std::isfinite(result) || result < 0 || result > 1)
        throw api_error("invalid_input");
    return result;
}

bool bool_value(const QJsonValue &value) {
    if (!value.isBool())
        throw api_error("invalid_input");
    return value.toBool();
}

QJsonArray array_value(const QJsonValue &value, const qsizetype limit) {
    const auto array = value.toArray();
    if (!value.isArray() || array.size() > limit)
        throw api_error("invalid_input");
    return array;
}

QStringList strings_value(const QJsonValue &value, const qsizetype limit, const qsizetype length) {
    QStringList values;
    const auto array = array_value(value, limit);
    values.reserve(array.size());
    for (const auto &item : array)
        values.append(string_value(item, length));
    return values;
}

void read_string(const QJsonObject &object, const QString &key, QString &output,
                 const qsizetype limit = catalog_limits::text_length) {
    if (object.contains(key))
        output = string_value(object.value(key), limit);
}

void read_bool(const QJsonObject &object, const QString &key, bool &output) {
    if (object.contains(key))
        output = bool_value(object.value(key));
}

QString workspace_kind(const workspace_item_kind kind) {
    switch (kind) {
    case workspace_item_kind::application:
        return "application";
    case workspace_item_kind::file:
        return "file";
    case workspace_item_kind::folder:
        return "folder";
    case workspace_item_kind::url:
        return "url";
    }
    return {};
}

QJsonObject project(const app_record &value, const bool sensitive) {
    QJsonObject object{{"id", QString::number(value.id)},
                       {"name", value.name},
                       {"favorite", value.favorite},
                       {"aliases", QJsonArray::fromStringList(value.aliases)}};
    if (sensitive) {
        object.insert("tags", QJsonArray::fromStringList(value.tags));
        object.insert("path", value.path);
        object.insert("targetKind", Application::target_kind(value));
        object.insert("arguments", value.arguments);
        object.insert("workingDirectory", value.working_directory);
        object.insert("defaultLaunchProfile", value.default_launch_profile);
        object.insert("installationDirectory", value.installation_directory);
        object.insert("iconPath", value.icon_path);
        object.insert("executablePath", value.executable_path);
    }
    return object;
}

QJsonObject project(const QString &value, const bool) {
    return {{"id", value}, {"name", value}};
}

QJsonObject project(const saved_filter &value, const bool sensitive) {
    QJsonObject object{{"id", QString::number(value.id)},
                       {"name", value.name},
                       {"section", value.section},
                       {"sortMode", value.sort_mode},
                       {"sortOrder", static_cast<int>(value.sort_order)}};
    if (sensitive) {
        object.insert("query", value.query);
        object.insert("tag", value.tag);
    }
    return object;
}

QJsonObject project_item(const workspace_item &item) {
    QJsonObject object{
        {"id", item.id ? QJsonValue(QString::number(item.id)) : QJsonValue::Null},
        {"kind", workspace_kind(item.kind)},
        {"applicationId", item.application_id ? QJsonValue(QString::number(item.application_id)) : QJsonValue::Null},
        {"target", item.target},
        {"displayName", item.display_name},
        {"launchProfile", item.launch_profile},
        {"enabled", item.enabled},
        {"reuseExisting", item.reuse_existing}};
    if (item.placement) {
        const auto &placement = *item.placement;
        object.insert("placement", QJsonObject{{"monitorId", placement.monitor_id},
                                               {"x", placement.geometry.x()},
                                               {"y", placement.geometry.y()},
                                               {"width", placement.geometry.width()},
                                               {"height", placement.geometry.height()},
                                               {"maximized", placement.maximized}});
    }
    if (item.browser_set)
        object.insert("browserSet", QJsonObject{{"privateWindow", item.browser_set->private_window},
                                                {"urls", QJsonArray::fromStringList(item.browser_set->urls)}});
    return object;
}

QJsonObject project(const workspace_record &value, const bool sensitive) {
    QJsonObject object{{"id", QString::number(value.id)}, {"name", value.name}, {"itemCount", value.items.size()}};
    if (sensitive) {
        QJsonArray items;
        for (const auto &item : value.items)
            items.append(project_item(item));
        object.insert("items", items);
    }
    return object;
}

QJsonObject project_step(const scenario_step &step) {
    return {{"applicationId", QString::number(step.application_id)},
            {"delayMs", step.delay_ms},
            {"enabled", step.enabled},
            {"launchProfile", step.launch_profile}};
}

QJsonObject project(const scenario_record &value, const bool sensitive) {
    QJsonObject object{{"id", QString::number(value.id)}, {"name", value.name}};
    if (sensitive) {
        QJsonArray steps;
        for (const auto &step : value.steps)
            steps.append(project_step(step));
        object.insert("steps", steps);
    }
    return object;
}

template <typename T> QString record_id(const T &item) {
    if constexpr (std::is_same_v<T, QString>)
        return item;
    else
        return QString::number(item.id);
}

QJsonObject project(const record &value, const bool sensitive) {
    return std::visit(
        [sensitive](const auto &item) -> QJsonObject {
            if constexpr (std::is_same_v<std::decay_t<decltype(item)>, std::monostate>)
                return {};
            else
                return project(item, sensitive);
        },
        value);
}

// Keep selectors out of the v1 plugin read API. Local previews and transaction guards need the full rule.
QJsonObject review_record(const record &value) {
    auto fields = project(value, true);
    if (const auto *filter = std::get_if<saved_filter>(&value); filter && filter->collection) {
        const auto &rule = *filter->collection;
        fields.insert("smartFolder", QJsonObject{{"paused", rule.paused}, {"excludedCount", rule.excluded.size()}});
    }
    if (const auto *workspace = std::get_if<workspace_record>(&value)) {
        auto items = fields.value("items").toArray();
        for (qsizetype i = 0; i < items.size(); ++i) {
            const auto &resource = workspace->items.at(i);
            auto item = items.at(i).toObject();
            if (resource.condition)
                item.insert("condition", foradeck::workspace_condition_json(*resource.condition));
            if (resource.requires_ready)
                item.insert("requiresReady", true);
            items[i] = item;
        }
        fields.insert("items", items);
    }
    return fields;
}

QJsonObject exact_record(const record &value) {
    auto fields = review_record(value);
    if (const auto *app = std::get_if<app_record>(&value)) {
        fields.insert("configurationId", QString::number(app->configuration_id));
        fields.insert("sources", QJsonArray::fromStringList(app->discovery_sources));
    }
    // A pending rename must not roll back exclusions or a pause. Keep these paths out of the plugin API.
    if (const auto *filter = std::get_if<saved_filter>(&value); filter && filter->collection)
        fields.insert("fileCollection", filter->collection->serialize());
    return fields;
}

template <typename Item> record find_number(const QVector<Item> &values, const qint64 id) {
    const auto found = std::ranges::find(values, id, &Item::id);
    return found == values.end() ? record{} : record{*found};
}

QString find_tag(const QStringList &tags, const QString &id) {
    if (tags.contains(id))
        return id;
    const auto key = tag_name_key(id);
    const auto found = std::ranges::find_if(tags, [&](const auto &name) { return tag_name_key(name) == key; });
    return found == tags.end() ? QString{} : *found;
}

record find_record(const catalog_snapshot &snapshot, const collection kind, const QString &id) {
    if (kind == collection::tags) {
        const auto name = find_tag(snapshot.tags, id);
        return name.isEmpty() ? record{} : record{name};
    }
    const auto key = numeric_id(id);
    switch (kind) {
    case collection::applications:
        return find_number(snapshot.applications, key);
    case collection::filters:
        return find_number(snapshot.filters, key);
    case collection::workspaces:
        return find_number(snapshot.workspaces, key);
    case collection::scenarios:
        return find_number(snapshot.scenarios, key);
    case collection::tags:
        break;
    }
    return {};
}

QByteArray signature(const QByteArray &key, const QByteArray &data) {
    return QMessageAuthenticationCode::hash(data, key, QCryptographicHash::Sha256);
}

QString revision(const QJsonObject &visible, const collection kind, const quint64 profile, const QByteArray &key) {
    const auto data = QJsonDocument(QJsonArray{collection_name(kind), QString::number(profile), visible})
                          .toJson(QJsonDocument::Compact);
    return QString::fromLatin1(signature(key, data).toHex());
}

QJsonObject visible_record(const record &value, const bool sensitive, const collection kind, const quint64 profile,
                           const QByteArray &key) {
    auto object = project(value, sensitive);
    object.insert("revision", revision(object, kind, profile, key));
    return object;
}

QString encode_cursor(const QString &id, const collection kind, const quint64 profile, const QByteArray &key) {
    const auto data =
        QJsonDocument(QJsonArray{collection_name(kind), QString::number(profile), id}).toJson(QJsonDocument::Compact);
    return QString::fromLatin1((signature(key, data) + data).toBase64(QByteArray::Base64UrlEncoding));
}

QString decode_cursor(const QJsonValue &value, const collection kind, const quint64 profile, const QByteArray &key) {
    if (value.isUndefined() || value.isNull())
        return {};
    const auto cursor = string_value(value, 2048);
    const auto bytes = QByteArray::fromBase64(cursor.toLatin1(),
                                              QByteArray::Base64UrlEncoding | QByteArray::AbortOnBase64DecodingErrors);
    constexpr int digest_size = 32;
    const auto data = bytes.mid(digest_size);
    if (bytes.size() <= digest_size || bytes.first(digest_size) != signature(key, data))
        throw api_error("invalid_input");
    const auto parts = QJsonDocument::fromJson(data).array();
    if (parts.size() != 3 || parts.at(0).toString() != collection_name(kind) ||
        parts.at(1).toString() != QString::number(profile))
        throw api_error("invalid_input");
    return input_id(kind, parts.at(2));
}

template <typename T>
QJsonValue query_records(const QVector<T> &values, const QJsonObject &options, const bool sensitive,
                         const collection kind, const quint64 profile, const QByteArray &key, const action operation) {
    if (operation == action::count)
        check_keys(options, {"query"_L1, "favorite"_L1});
    else
        check_keys(options, {"limit"_L1, "cursor"_L1, "query"_L1, "favorite"_L1, "tag"_L1});
    const auto query = options.contains("query") ? string_value(options.value("query"), 128).trimmed() : QString{};
    const auto tag_filter = options.contains("tag") ? input_id(collection::tags, options.value("tag")) : QString{};
    const auto favorite = options.value("favorite");
    if (!favorite.isUndefined() && (kind != collection::applications || !favorite.isBool()))
        throw api_error("invalid_input");
    const auto contains = [&](const QString &text) { return text.contains(query, Qt::CaseInsensitive); };
    const auto matches = [&](const T &value) {
        if constexpr (std::is_same_v<T, app_record>) {
            if (!tag_filter.isEmpty() && !has_tag(value.tags, tag_filter))
                return false;
            if (!favorite.isUndefined() && favorite.toBool() != value.favorite)
                return false;
            return query.isEmpty() || contains(value.name) || std::ranges::any_of(value.aliases, contains);
        } else if constexpr (std::is_same_v<T, QString>)
            return query.isEmpty() || contains(value);
        else
            return query.isEmpty() || contains(value.name);
    };
    if (operation == action::count)
        return static_cast<qint64>(std::ranges::count_if(values, matches));

    // Bind filtered cursors to their options without exposing the query or increasing the frame size.
    const auto cursor_key =
        query.isEmpty() && favorite.isUndefined() && tag_filter.isEmpty()
            ? key
            : signature(
                  key, QJsonDocument(QJsonArray{"cursor", query, favorite, tag_filter}).toJson(QJsonDocument::Compact));
    const auto limit = options.contains("limit") ? int_value(options.value("limit"), 1, 100) : 25;
    const auto cursor = decode_cursor(options.value("cursor"), kind, profile, cursor_key);
    const auto after = [&] {
        if constexpr (std::is_same_v<T, QString>)
            return cursor;
        else
            return cursor.isEmpty() ? 0 : numeric_id(cursor);
    }();
    const auto value_key = [](const T &value) -> decltype(after) {
        if constexpr (std::is_same_v<T, QString>)
            return value;
        else
            return value.id;
    };
    QVector<const T *> matching;
    matching.reserve(values.size());
    for (const auto &value : values)
        if (value_key(value) > after && matches(value))
            matching.append(&value);
    const auto selected = std::min<qsizetype>(matching.size(), limit);
    std::ranges::partial_sort(matching, matching.begin() + selected, std::less<>{},
                              [&](const T *value) { return value_key(*value); });
    QJsonArray items;
    QString last_id;
    qsizetype size = 0;
    const auto max_bytes = plugin_protocol::max_frame_size - 4096;
    for (const auto *value : matching) {
        if (items.size() >= limit)
            break;
        const auto item = visible_record(record{*value}, sensitive, kind, profile, key);
        size += QJsonDocument(item).toJson(QJsonDocument::Compact).size() + 1;
        if (size > max_bytes) {
            if (items.isEmpty())
                throw api_error("result_too_large");
            break;
        }
        items.append(item);
        last_id = record_id(*value);
    }
    return QJsonObject{{"items", items},
                       {"nextCursor", items.size() < matching.size()
                                          ? QJsonValue(encode_cursor(last_id, kind, profile, cursor_key))
                                          : QJsonValue::Null}};
}

QJsonValue query_collection(const catalog_snapshot &snapshot, const QJsonObject &options, const bool sensitive,
                            const collection kind, const quint64 profile, const QByteArray &key,
                            const action operation) {
    const auto query = [&](const auto &values) {
        return query_records(values, options, sensitive, kind, profile, key, operation);
    };
    switch (kind) {
    case collection::applications:
        return query(snapshot.applications);
    case collection::tags:
        return query(snapshot.tags);
    case collection::filters:
        return query(snapshot.filters);
    case collection::workspaces:
        return query(snapshot.workspaces);
    case collection::scenarios:
        return query(snapshot.scenarios);
    }
    throw api_error("unknown_method");
}

app_record application_draft(app_record item, const QJsonObject &patch, const QStringList &tag_names) {
    check_keys(patch, {"name"_L1, "path"_L1, "targetKind"_L1, "arguments"_L1, "workingDirectory"_L1,
                       "defaultLaunchProfile"_L1, "favorite"_L1, "tags"_L1, "aliases"_L1});
    const auto old_path = item.path;
    const auto old_kind = Application::target_kind(item);
    read_string(patch, "name", item.name, 256);
    read_string(patch, "path", item.path);
    read_string(patch, "targetKind", item.target_kind, 32);
    read_string(patch, "arguments", item.arguments);
    read_string(patch, "workingDirectory", item.working_directory);
    read_string(patch, "defaultLaunchProfile", item.default_launch_profile, 1024);
    read_bool(patch, "favorite", item.favorite);
    if (patch.contains("aliases")) {
        QSet<QString> keys;
        item.aliases.clear();
        for (auto alias : strings_value(patch.value("aliases"), 32, 256)) {
            alias = alias.trimmed();
            const auto key = tag_name_key(alias);
            if (!keys.contains(key))
                item.aliases.append(alias);
            keys.insert(key);
        }
    }
    if (patch.contains("tags")) {
        item.tags.clear();
        for (const auto &name : strings_value(patch.value("tags"), catalog_limits::tags_per_application, 64)) {
            auto canonical = find_tag(tag_names, name);
            if (canonical.isEmpty())
                canonical = find_tag(item.tags, name);
            if (canonical.isEmpty())
                canonical = name;
            if (!item.tags.contains(canonical))
                item.tags.append(canonical);
        }
        std::ranges::sort(item.tags, [](const auto &a, const auto &b) { return a.toUtf8() < b.toUtf8(); });
    }
    if (patch.contains("path"))
        item.path = QDir::fromNativeSeparators(item.path);
    if (patch.contains("workingDirectory"))
        item.working_directory = QDir::fromNativeSeparators(item.working_directory);
    if (old_path != item.path || old_kind != Application::target_kind(item)) {
        item.installation_directory.clear();
        item.executable_path.clear();
        item.icon_path.clear();
    }
    if (item.path.startsWith(':') || item.working_directory.startsWith(':'))
        throw api_error("invalid_input");
    // This validation checks target syntax and field limits. Resolve files only in the confirmed worker operation.
    Database::validate_application(item);
    return item;
}

QString tag_draft(const QString &old_name, const QJsonObject &patch, const QStringList &tags) {
    check_keys(patch, {"name"_L1});
    const auto name = string_value(patch.value("name"), 64);
    if (!valid_tag_name(name) || std::ranges::any_of(tags, [&](const auto &tag) {
            return tag != old_name && tag_name_key(tag) == tag_name_key(name);
        }))
        throw api_error("invalid_input");
    return name;
}

saved_filter filter_draft(saved_filter item, const QJsonObject &patch) {
    check_keys(patch, {"name"_L1, "query"_L1, "section"_L1, "tag"_L1, "sortMode"_L1, "sortOrder"_L1});
    read_string(patch, "name", item.name, 128);
    read_string(patch, "query", item.query);
    read_string(patch, "section", item.section, 32);
    read_string(patch, "tag", item.tag, 64);
    if (patch.contains("sortMode"))
        item.sort_mode = int_value(patch.value("sortMode"), 0, 4);
    if (patch.contains("sortOrder"))
        item.sort_order = static_cast<Qt::SortOrder>(int_value(patch.value("sortOrder"), 0, 1));
    if (item.name.trimmed().isEmpty() ||
        (item.collection && (item.section == "running" || !item.collection->accepts_query(item.query))) ||
        (item.section != "library" && item.section != "favorites" && item.section != "running") ||
        (!item.tag.isEmpty() && !valid_tag_name(item.tag)))
        throw api_error("invalid_input");
    return item;
}

// A draft and its preview share one immutable snapshot. The transaction gets its own index.
class ApplicationIndex {
    const QVector<app_record> &applications;
    QHash<qint64, const app_record *> by_id;

public:
    explicit ApplicationIndex(const catalog_snapshot &snapshot) : applications(snapshot.applications) {}

    const app_record &require(const qint64 id) {
        if (by_id.isEmpty()) {
            by_id.reserve(applications.size());
            for (const auto &app : applications)
                by_id.insert(app.id, &app);
        }
        const auto *app = by_id.value(id);
        if (!app)
            throw api_error("stale_target");
        return *app;
    }
};

workspace_item workspace_item_draft(const QJsonObject &draft, const workspace_record &previous) {
    check_keys(draft,
               {"id"_L1, "kind"_L1, "applicationId"_L1, "target"_L1, "displayName"_L1, "launchProfile"_L1, "enabled"_L1,
                "reuseExisting"_L1, "placement"_L1, "browserSet"_L1, "condition"_L1, "requiresReady"_L1});
    workspace_item item;
    if (draft.contains("id") && !draft.value("id").isNull()) {
        item.id = numeric_id(string_value(draft.value("id"), 32));
        if (std::ranges::find(previous.items, item.id, &workspace_item::id) == previous.items.end())
            throw api_error("stale_target");
    }
    constexpr workspace_item_kind kinds[]{workspace_item_kind::application, workspace_item_kind::file,
                                          workspace_item_kind::folder, workspace_item_kind::url};
    const auto name = string_value(draft.value("kind"), 32);
    const auto kind = std::ranges::find(kinds, name, workspace_kind);
    if (kind == std::end(kinds))
        throw api_error("invalid_input");
    item.kind = *kind;
    if (draft.contains("applicationId") && !draft.value("applicationId").isNull())
        item.application_id = numeric_id(string_value(draft.value("applicationId"), 32));
    read_string(draft, "target", item.target, 4096);
    read_string(draft, "displayName", item.display_name, 256);
    read_string(draft, "launchProfile", item.launch_profile, 1024);
    read_bool(draft, "enabled", item.enabled);
    read_bool(draft, "reuseExisting", item.reuse_existing);
    read_bool(draft, "requiresReady", item.requires_ready);
    if (draft.contains("condition")) {
        item.condition = foradeck::workspace_condition_from_json(object_value(draft.value("condition")));
        if (!item.condition || !foradeck::valid_workspace_condition(*item.condition))
            throw api_error("invalid_input");
    }
    if (draft.contains("placement")) {
        const auto placement = object_value(draft.value("placement"));
        check_keys(placement, {"monitorId"_L1, "x"_L1, "y"_L1, "width"_L1, "height"_L1, "maximized"_L1});
        item.placement = workspace_placement{
            string_value(placement.value("monitorId"), 256),
            QRectF(fraction_value(placement.value("x")), fraction_value(placement.value("y")),
                   fraction_value(placement.value("width")), fraction_value(placement.value("height"))),
            false};
        read_bool(placement, "maximized", item.placement->maximized);
    }
    if (draft.contains("browserSet")) {
        const auto set = object_value(draft.value("browserSet"));
        check_keys(set, {"privateWindow"_L1, "urls"_L1});
        item.browser_set =
            workspace_browser_set{false, strings_value(set.value("urls"), foradeck::workspace_browser_url_limit, 4096)};
        read_bool(set, "privateWindow", item.browser_set->private_window);
    }
    if (!item.application_id && item.kind == workspace_item_kind::application) {
        const auto old = std::ranges::find(previous.items, item.id, &workspace_item::id);
        if (old == previous.items.end() || old->application_id || old->kind != workspace_item_kind::application)
            throw api_error("invalid_input");
    }
    return item;
}

workspace_record workspace_draft(workspace_record item, const QJsonObject &patch, ApplicationIndex &applications) {
    check_keys(patch, {"name"_L1, "items"_L1});
    read_string(patch, "name", item.name, 128);
    item.name = item.name.trimmed();
    if (patch.contains("items")) {
        const auto previous = item;
        item.items.clear();
        for (const auto &value : array_value(patch.value("items"), foradeck::workspace_item_limit))
            item.items.append(workspace_item_draft(object_value(value), previous));
    }
    for (auto &entry : item.items) {
        if (entry.application_id && (!entry.browser_set || entry.display_name.isEmpty())) {
            entry.display_name = applications.require(entry.application_id).name.left(256);
            entry.display_name.removeIf(
                [](const QChar character) { return character.category() == QChar::Other_Control; });
        }
    }
    if (!foradeck::workspace_record_issue(item).isEmpty())
        throw api_error("invalid_input");
    return item;
}

scenario_record scenario_draft(scenario_record item, const QJsonObject &patch, ApplicationIndex &applications) {
    check_keys(patch, {"name"_L1, "steps"_L1});
    read_string(patch, "name", item.name, 128);
    if (patch.contains("steps")) {
        item.steps.clear();
        for (const auto &value : array_value(patch.value("steps"), 1000)) {
            const auto step = object_value(value);
            check_keys(step, {"applicationId"_L1, "delayMs"_L1, "enabled"_L1, "launchProfile"_L1});
            scenario_step parsed;
            parsed.application_id = numeric_id(string_value(step.value("applicationId"), 32));
            applications.require(parsed.application_id);
            if (step.contains("delayMs"))
                parsed.delay_ms = int_value(step.value("delayMs"), 0, 3600000);
            read_bool(step, "enabled", parsed.enabled);
            read_string(step, "launchProfile", parsed.launch_profile, 1024);
            if (!Application::valid_launch_profile_id(parsed.launch_profile))
                throw api_error("invalid_input");
            item.steps.append(parsed);
        }
    }
    if (item.name.trimmed().isEmpty() || item.steps.isEmpty())
        throw api_error("invalid_input");
    return item;
}

template <typename T> T existing_or_new(const record &item) {
    const auto *value = std::get_if<T>(&item);
    return value ? *value : T{};
}

record prepare_draft(const catalog_snapshot &snapshot, ApplicationIndex &applications, const collection kind,
                     const record &before, const QJsonObject &draft) {
    switch (kind) {
    case collection::applications:
        return application_draft(existing_or_new<app_record>(before), draft, snapshot.tags);
    case collection::tags:
        return tag_draft(existing_or_new<QString>(before), draft, snapshot.tags);
    case collection::filters:
        return filter_draft(existing_or_new<saved_filter>(before), draft);
    case collection::workspaces:
        return workspace_draft(existing_or_new<workspace_record>(before), draft, applications);
    case collection::scenarios:
        return scenario_draft(existing_or_new<scenario_record>(before), draft, applications);
    }
    throw api_error("unknown_method");
}

bool changes_launch_target(const collection kind, const QJsonObject &draft) {
    switch (kind) {
    case collection::applications:
        return draft.contains("path") || draft.contains("targetKind") || draft.contains("arguments") ||
               draft.contains("workingDirectory") || draft.contains("defaultLaunchProfile");
    case collection::workspaces:
        return draft.contains("items");
    case collection::scenarios:
        return draft.contains("steps");
    default:
        return false;
    }
}

QJsonObject update_preview(const QJsonObject &before, const QJsonObject &after) {
    return {{"before", before.isEmpty() ? QJsonValue::Null : QJsonValue(before)},
            {"after", after.isEmpty() ? QJsonValue::Null : QJsonValue(after)}};
}

QJsonArray application_links(const catalog_snapshot &snapshot, const qint64 id, const action operation) {
    QJsonArray links;
    for (const auto &workspace : snapshot.workspaces) {
        if (std::ranges::find(workspace.items, id, &workspace_item::application_id) == workspace.items.end())
            continue;
        auto updated = workspace;
        if (operation == action::remove)
            for (auto &item : updated.items)
                if (item.application_id == id)
                    item.application_id = 0;
        auto entry = update_preview(review_record(workspace), review_record(updated));
        entry.insert("collection", collection_name(collection::workspaces));
        links.append(entry);
    }
    for (const auto &scenario : snapshot.scenarios) {
        if (std::ranges::find(scenario.steps, id, &scenario_step::application_id) == scenario.steps.end())
            continue;
        auto updated = scenario;
        if (operation == action::remove)
            updated.steps.removeIf([&](const auto &step) { return step.application_id == id; });
        auto entry = update_preview(project(scenario, true), project(updated, true));
        entry.insert("collection", collection_name(collection::scenarios));
        links.append(entry);
    }
    return links;
}

QJsonArray tag_links(const catalog_snapshot &snapshot, const QString &old_name, const QString &new_name) {
    QJsonArray links;
    for (const auto &app : snapshot.applications) {
        if (!app.tags.contains(old_name))
            continue;
        auto tags = app.tags;
        if (new_name.isEmpty())
            tags.removeAll(old_name);
        else
            tags.replace(tags.indexOf(old_name), new_name);
        std::ranges::sort(tags, [](const auto &a, const auto &b) { return a.toUtf8() < b.toUtf8(); });
        QJsonObject entry{{"collection", collection_name(collection::applications)},
                          {"id", QString::number(app.id)},
                          {"name", app.name},
                          {"before", QJsonArray::fromStringList(app.tags)},
                          {"after", QJsonArray::fromStringList(tags)}};
        links.append(entry);
    }
    for (const auto &saved : snapshot.filters) {
        auto updated = saved;
        updated.query = search_query::rewrite_tag(saved.query, old_name, new_name);
        if (tag_name_key(saved.tag) == tag_name_key(old_name))
            updated.tag = new_name;
        if (updated.query == saved.query && updated.tag == saved.tag)
            continue;
        if (updated.query.size() > catalog_limits::text_length)
            throw api_error("invalid_input");
        auto entry = update_preview(project(saved, true), project(updated, true));
        entry.insert("collection", collection_name(collection::filters));
        links.append(entry);
    }
    return links;
}

QJsonArray impacted_records(const catalog_snapshot &snapshot, ApplicationIndex &applications, const record &before,
                            const record &after, const action operation, const bool launch_targets) {
    QJsonArray links;
    if (const auto *app = std::get_if<app_record>(&before)) {
        if (launch_targets || operation == action::remove)
            links = application_links(snapshot, app->id, operation);
    }
    if (const auto *tag = std::get_if<QString>(&before))
        links = tag_links(snapshot, *tag, existing_or_new<QString>(after));
    if (operation == action::remove || launch_targets) {
        const auto *app = std::get_if<app_record>(&before);
        const auto *scenario = std::get_if<scenario_record>(&before);
        for (const auto &shortcut : snapshot.target_shortcuts) {
            if ((app && !shortcut.scenario && shortcut.target_id == app->id) ||
                (scenario && shortcut.scenario && shortcut.target_id == scenario->id)) {
                const auto next =
                    operation == action::remove ? QJsonValue(QJsonValue::Null) : QJsonValue(shortcut.sequence);
                links.append(QJsonObject{{"shortcut", shortcut.sequence}, {"after", next}});
            }
        }
    }
    QSet<qint64> references;
    if (const auto *workspace = std::get_if<workspace_record>(&after))
        for (const auto &item : workspace->items)
            if (item.application_id)
                references.insert(item.application_id);
    if (const auto *scenario = std::get_if<scenario_record>(&after))
        for (const auto &step : scenario->steps)
            references.insert(step.application_id);
    auto sorted = references.values();
    std::ranges::sort(sorted);
    for (const auto id : sorted)
        links.append(QJsonObject{{"linkedApplication", project(applications.require(id), true)}});

    return links;
}

void apply(Manager &manager, const record &before, const record &after, const catalog_write_check &check) {
    if (std::holds_alternative<std::monostate>(after)) {
        if (const auto *app = std::get_if<app_record>(&before))
            manager.remove_applications({app->id}, true, check);
        else if (const auto *tag = std::get_if<QString>(&before))
            manager.remove_tag(*tag, check);
        else if (const auto *filter = std::get_if<saved_filter>(&before))
            manager.remove_filter(filter->id, check);
        else if (const auto *workspace = std::get_if<workspace_record>(&before))
            manager.remove_workspace(workspace->id, check);
        else if (const auto *scenario = std::get_if<scenario_record>(&before))
            manager.remove_scenario(scenario->id, check);
        return;
    }
    if (const auto *app = std::get_if<app_record>(&after))
        manager.save_application(*app, check);
    else if (const auto *tag = std::get_if<QString>(&after))
        manager.save_tag(existing_or_new<QString>(before), *tag, check);
    else if (const auto *filter = std::get_if<saved_filter>(&after))
        manager.save_filter(*filter, check);
    else if (const auto *workspace = std::get_if<workspace_record>(&after))
        manager.save_workspace(*workspace, check);
    else if (const auto *scenario = std::get_if<scenario_record>(&after))
        manager.save_scenario(*scenario, check);
}

template <typename T, typename Equals>
bool unchanged(const QVector<T> &before, const QVector<T> &after, Equals equals) {
    return (before.constData() == after.constData() && before.size() == after.size()) ||
           std::ranges::equal(before, after, equals);
}

bool application_basic_equal(const app_record &a, const app_record &b) {
    return std::tie(a.id, a.name, a.favorite, a.aliases) == std::tie(b.id, b.name, b.favorite, b.aliases);
}

bool application_sensitive_equal(const app_record &a, const app_record &b) {
    return std::tie(a.path, a.target_kind, a.arguments, a.working_directory, a.default_launch_profile,
                    a.installation_directory, a.icon_path, a.executable_path, a.tags) ==
           std::tie(b.path, b.target_kind, b.arguments, b.working_directory, b.default_launch_profile,
                    b.installation_directory, b.icon_path, b.executable_path, b.tags);
}

bool filter_basic_equal(const saved_filter &a, const saved_filter &b) {
    return std::tie(a.id, a.name, a.section, a.sort_mode, a.sort_order) ==
           std::tie(b.id, b.name, b.section, b.sort_mode, b.sort_order);
}

bool scenario_steps_equal(const scenario_record &a, const scenario_record &b) {
    return unchanged(a.steps, b.steps, [](const auto &x, const auto &y) {
        return std::tie(x.application_id, x.delay_ms, x.enabled, x.launch_profile) ==
               std::tie(y.application_id, y.delay_ms, y.enabled, y.launch_profile);
    });
}

bool profile_unavailable(const DesktopService &service) {
    return !service.is_ready() || service.profile_busy() || service.restart_required();
}

QJsonArray created_tags(const catalog_snapshot &snapshot, const record &value) {
    QJsonArray tags;
    if (const auto *app = std::get_if<app_record>(&value))
        for (const auto &tag : app->tags)
            if (find_tag(snapshot.tags, tag).isEmpty())
                tags.append(tag);
    return tags;
}
}

PluginCatalog::PluginCatalog(DesktopService &service, QWidget *confirmation_parent, QObject *parent)
    : QObject(parent), service(service), confirmation_parent(confirmation_parent),
      revision_key(QUuid::createUuid().toRfc4122() + QUuid::createUuid().toRfc4122()), observed(service.catalog()) {
    connect(&service, &DesktopService::catalog_changed, this, &PluginCatalog::catalog_changed);
    connect(&service, &DesktopService::profile_state_changed, this, &PluginCatalog::cancel_inactive);
    const auto saved = [this](const quint64 request, const qint64 id) {
        if (queued.contains(request))
            saved_ids.insert(request, id);
    };
    connect(&service, &DesktopService::application_saved, this, saved);
    connect(&service, &DesktopService::scenario_saved, this, saved);
    connect(&service, &DesktopService::workspace_saved, this, saved);
    connect(&service, &DesktopService::operation_changed, this, [this](const operation_result &operation) {
        if (operation.state == operation_state::loading)
            return;
        if (auto complete = queued.take(operation.id))
            complete(error("store_error"));
    });
}

void PluginCatalog::cancel_inactive() {
    if (confirmation && (!confirmation_session->load() || profile_unavailable(service) ||
                         confirmation_profile != service.catalog_profile_revision->load()))
        confirmation->reject();
}

void PluginCatalog::catalog_changed() {
    cancel_inactive();
    const auto &current = service.catalog();
    const auto check = [this](const collection kind, const auto &before, const auto &after, auto basic,
                              auto sensitive) {
        if (!unchanged(before, after, basic))
            emit collection_changed(collection_name(kind), false);
        else if (!unchanged(before, after, sensitive))
            emit collection_changed(collection_name(kind), true);
    };
    const auto named_equal = [](const auto &a, const auto &b) { return a.id == b.id && a.name == b.name; };
    check(collection::applications, observed.applications, current.applications, application_basic_equal,
          application_sensitive_equal);
    if (observed.tags != current.tags)
        emit collection_changed(collection_name(collection::tags), false);
    check(collection::filters, observed.filters, current.filters, filter_basic_equal, [](const auto &a, const auto &b) {
        return a.query == b.query && a.tag == b.tag && a.collection == b.collection;
    });
    check(
        collection::workspaces, observed.workspaces, current.workspaces,
        [&](const auto &a, const auto &b) { return named_equal(a, b) && a.items.size() == b.items.size(); },
        [](const auto &a, const auto &b) { return a.items == b.items; });
    check(collection::scenarios, observed.scenarios, current.scenarios, named_equal, scenario_steps_equal);
    observed = current;
}

void PluginCatalog::call(const QString &method, const QJsonObject &params, const QSet<QString> &grants,
                         const std::shared_ptr<std::atomic_bool> &active, Completion complete, const QString &source) {
    submit(method, params, grants, active, std::move(complete), source, review::plugin);
}

void PluginCatalog::submit(const QString &method, const QJsonObject &params, const QSet<QString> &grants,
                           const std::shared_ptr<std::atomic_bool> &active, Completion complete, const QString &source,
                           const review approval) {
    try {
        const auto [kind, operation] = parse_method(method);
        const auto &name = collection_name(kind);
        const auto read = grants.contains(name + ".read");
        const auto sensitive = read && grants.contains(name + ".readSensitive");
        if (!active || !active->load() || (!read && operation != action::create) ||
            (operation == action::remove && !grants.contains(name + ".remove")) ||
            ((operation == action::create || operation == action::update) && !grants.contains(name + ".edit")))
            throw api_error("permission_denied");
        if (profile_unavailable(service))
            throw api_error("not_ready");

        const auto profile = service.catalog_profile_revision->load();
        const auto &snapshot = service.catalog();
        if (operation == action::list || operation == action::count) {
            check_keys(params, {"options"_L1});
            const auto options = params.contains("options") ? object_value(params.value("options")) : QJsonObject{};
            if (options.contains("tag") && (approval == review::plugin || kind != collection::applications ||
                                            !grants.contains("catalog.tags.read")))
                throw api_error("invalid_input");
            complete(result(query_collection(snapshot, options, sensitive, kind, profile, revision_key, operation)));
            return;
        }
        if (operation == action::get) {
            check_keys(params, {"id"_L1});
            const auto data = find_record(snapshot, kind, input_id(kind, params.value("id")));
            if (std::holds_alternative<std::monostate>(data))
                throw api_error("not_found");
            auto item = visible_record(data, sensitive, kind, profile, revision_key);
            if (QJsonDocument(item).toJson(QJsonDocument::Compact).size() > plugin_protocol::max_frame_size - 4096)
                throw api_error("result_too_large");
            complete(result(item));
            return;
        }
        if (confirmation || !queued.isEmpty())
            throw api_error("busy");
        if (!confirmation_parent)
            throw api_error("not_ready");

        if (operation == action::create)
            check_keys(params, {"draft"_L1});
        else if (operation == action::update)
            check_keys(params, {"target"_L1, "patch"_L1});
        else
            check_keys(params, {"target"_L1});

        const auto draft = operation == action::remove
                               ? QJsonObject{}
                               : object_value(params.value(operation == action::create ? "draft" : "patch"));
        if (operation != action::remove && draft.isEmpty())
            throw api_error("invalid_input");
        const auto launch_targets = changes_launch_target(kind, draft);
        if (launch_targets && !grants.contains(name + ".changeTargets"))
            throw api_error("permission_denied");
        if (kind == collection::applications && draft.contains("tags") && !grants.contains("catalog.tags.edit"))
            throw api_error("permission_denied");

        const auto target =
            operation == action::create ? proposal_target{} : target_value(kind, params.value("target"));
        const auto before = target.id.isEmpty() ? record{} : find_record(snapshot, kind, target.id);
        if (!target.id.isEmpty() && std::holds_alternative<std::monostate>(before))
            throw api_error("stale_target");
        if (!target.revision.isEmpty() &&
            (!read || target.revision != revision(project(before, sensitive), kind, profile, revision_key)))
            throw api_error("stale_target");
        ApplicationIndex applications(snapshot);
        const auto after =
            operation == action::remove ? record{} : prepare_draft(snapshot, applications, kind, before, draft);
        const auto automated = [](const record &value) {
            const auto *space = std::get_if<workspace_record>(&value);
            return space && std::ranges::any_of(space->items,
                                                [](const auto &item) { return item.condition || item.requires_ready; });
        };
        if (approval == review::plugin && draft.contains("items") && (automated(before) || automated(after)))
            throw api_error("permission_denied");
        const auto links = impacted_records(snapshot, applications, before, after, operation, launch_targets);
        const auto new_tags = created_tags(snapshot, after);

        auto preview = update_preview(review_record(before), review_record(after));
        preview.insert("collection", name);
        if (!links.isEmpty())
            preview.insert("linkedRecords", links);
        if (!new_tags.isEmpty())
            preview.insert("newTags", new_tags);

        const auto decide = [this, kind, operation, before, after, target, draft, links, new_tags, launch_targets,
                             profile, active, approval, complete = std::move(complete)](const int decision) {
            confirmation.clear();
            confirmation_session.reset();
            if (decision != QDialog::Accepted || !active->load()) {
                complete(outcome("cancelled"));
                return;
            }
            if (profile_unavailable(service) || profile != service.catalog_profile_revision->load()) {
                complete(error("stale_target"));
                return;
            }
            if (kind == collection::applications && operation == action::remove &&
                (service.workspace_runs().active() || service.workspace_runs().capturing() ||
                 service.is_scenario_active())) {
                complete(error("busy"));
                return;
            }
            auto response = std::make_shared<QJsonObject>();
            const auto verify_session = [active, profile, generation = service.catalog_profile_revision] {
                if (!active->load())
                    throw api_error("cancelled");
                if (profile != generation->load())
                    throw api_error("stale_target");
            };
            const auto request = service.enqueue("plugin_catalog", [kind, operation, before, after, target, draft,
                                                                    links, new_tags, launch_targets, verify_session,
                                                                    response](Manager &manager) {
                bool committed = false;
                try {
                    verify_session();
                    const catalog_write_check check{
                        [&](const catalog_snapshot &current) {
                            verify_session();
                            const auto fresh = target.id.isEmpty() ? record{} : find_record(current, kind, target.id);
                            if (exact_record(fresh) != exact_record(before))
                                throw api_error("stale_target");
                            try {
                                ApplicationIndex current_apps(current);
                                if (operation != action::remove &&
                                    review_record(prepare_draft(current, current_apps, kind, fresh, draft)) !=
                                        review_record(after))
                                    throw api_error("stale_target");
                                if (impacted_records(current, current_apps, fresh, after, operation, launch_targets) !=
                                        links ||
                                    created_tags(current, after) != new_tags)
                                    throw api_error("stale_target");
                            } catch (const api_error &) {
                                throw api_error("stale_target");
                            }
                            verify_session();
                        },
                        verify_session, &committed};
                    apply(manager, before, after, check);
                    *response = outcome("applied");
                } catch (const api_error &failure) {
                    *response = QByteArrayView(failure.code) == QByteArrayView("cancelled") ? outcome("cancelled")
                                                                                            : error(failure.code);
                } catch (const std::invalid_argument &) {
                    *response = error("invalid_input");
                } catch (const std::exception &) {
                    *response = error("store_error");
                }
                if (committed)
                    *response = outcome("applied");
            });
            queued.insert(request,
                          [this, request, response, complete, approval, after, target](const QJsonObject &fallback) {
                              const auto saved = saved_ids.take(request);
                              auto data = response->value("result").toObject();
                              if (approval != review::plugin && data.value("status") == "applied") {
                                  auto id = saved ? QString::number(saved) : target.id;
                                  if (const auto *tag = std::get_if<QString>(&after))
                                      id = *tag;
                                  if (const auto *filter = std::get_if<saved_filter>(&after); filter && !filter->id)
                                      for (const auto &item : service.catalog().filters)
                                          if (item.name == filter->name)
                                              id = QString::number(item.id);
                                  if (!id.isEmpty())
                                      data.insert("id", id);
                                  complete(result(data));
                                  return;
                              }
                              complete(response->isEmpty() ? fallback : *response);
                          });
        };
        if (approval == review::approved && operation != action::remove && !launch_targets && !automated(before) &&
            !automated(after)) {
            decide(QDialog::Accepted);
            return;
        }

        auto *dialog = new QDialog(confirmation_parent);
        dialog->setProperty("foradeckPluginProtected", true);
        confirmation = dialog;
        confirmation_session = active;
        confirmation_profile = profile;
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->setWindowTitle(approval == review::plugin ? tr("Plugin catalog proposal") : tr("Review AI changes"));
        auto *layout = new QVBoxLayout(dialog);
        auto *label =
            new QLabel((approval == review::plugin ? tr("Review the catalog change requested by %1.")
                                                   : tr("Review the change requested by %1."))
                           .arg(source.isEmpty() ? tr("a loaded plugin") : ai_review::escape_format_controls(source)),
                       dialog);
        label->setTextFormat(Qt::PlainText);
        label->setWordWrap(true);
        layout->addWidget(label);
        ai_review::add_summary(layout, ai_review::catalog_summary(preview), preview, tr("Proposed catalog changes"));
        if (kind == collection::applications && operation == action::remove) {
            auto *exclusions =
                new QLabel(tr("Removal also excludes this launch target from future discovery."), dialog);
            exclusions->setWordWrap(true);
            layout->addWidget(exclusions);
        }
        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, dialog);
        buttons->button(QDialogButtonBox::Ok)->setText(tr("Apply change"));
        buttons->button(QDialogButtonBox::Ok)->setAutoDefault(false);
        buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
        buttons->button(QDialogButtonBox::Cancel)->setFocus();
        layout->addWidget(buttons);
        connect(buttons, &QDialogButtonBox::accepted, dialog, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::reject);
        connect(dialog, &QDialog::finished, this, decide);
        dialog->resize(600, 420);
        dialog->open();
    } catch (const api_error &failure) {
        complete(error(failure.code));
    } catch (const std::invalid_argument &) {
        complete(error("invalid_input"));
    }
}
