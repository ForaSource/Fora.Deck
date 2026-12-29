#include <algorithm>
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSettings>

#include "AssistantTools.h"
#include "CatalogTypes.h"
#include "PluginProtocol.h"
#include "ProfileSettings.h"
#include "WorkspaceTypes.h"

namespace foradeck::ai {
namespace {
QString digest(const QByteArray &input) {
    return QString::fromLatin1(QCryptographicHash::hash(input, QCryptographicHash::Sha256).toHex());
}

QJsonObject schema(const QStringList &arguments) {
    QJsonObject properties;
    QJsonArray required;
    for (auto key : arguments) {
        if (key.endsWith('?'))
            key.chop(1);
        else
            required.append(key);
        QJsonObject type{{"type", "string"}, {"maxLength", 4096}};
        if (key == "draft" || key == "patch" || key == "values") {
            type = {{"type", "object"}};
        } else if (key == "arguments" || key == "ids" || key == "tags" || key == "fields") {
            const auto maximum = key == "ids" ? catalog_limits::applications : key == "arguments" ? 256 : 100;
            type = {{"type", "array"}, {"items", QJsonObject{{"type", "string"}}}, {"maxItems", maximum}};
        } else if (key == "offset" || key == "limit") {
            type = {
                {"type", "integer"}, {"minimum", key == "limit" ? 1 : 0}, {"maximum", key == "limit" ? 100 : 1000000}};
        } else if (key == "favorite" || key == "newInstance" || key == "windows" || key == "titles" || key == "names" ||
                   key == "enabled") {
            type = {{"type", "boolean"}};
        }
        properties.insert(key, type);
    }
    return {{"type", "object"}, {"properties", properties}, {"required", required}, {"additionalProperties", false}};
}

bool valid_field(const QJsonValue &value, const QJsonObject &definition) {
    const auto type = definition.value("type");
    if (type == "string")
        return value.isString() && value.toString().size() <= definition.value("maxLength").toInt() &&
               !value.toString().contains(QChar::Null);
    if (type == "integer")
        return value.isDouble() && value.toInt(-1) >= definition.value("minimum").toInt() &&
               value.toInt(-1) <= definition.value("maximum").toInt();
    if (type == "boolean")
        return value.isBool();
    if (type == "object")
        return value.isObject() && !value.toObject().isEmpty();
    if (type != "array" || !value.isArray() || value.toArray().size() > definition.value("maxItems").toInt())
        return false;
    return std::ranges::all_of(value.toArray(), [](const QJsonValue &item) {
        return item.isString() && item.toString().size() <= 32768 && !item.toString().contains(QChar::Null);
    });
}

QList<tool> registry() {
    QList<tool> result;
    const auto add = [&](const QString &name, const QString &purpose, const QStringList &permissions,
                         const QStringList &args, bool write = false, bool protect = false,
                         const QString &collection = {}, const QString &operation = {}) {
        result.append({"foradeck_" + name, purpose, permissions, schema(args), write, protect, collection, operation});
    };
    const auto collection = [&](const QString &noun, const QString &plural, const QString &path, const QString &info) {
        const auto read = plural + ".read";
        const auto edit = plural + ".edit";
        const auto remove = plural + ".remove";
        auto add_grant = plural == "apps" ? QStringList{"apps.add", "targets.edit"} : QStringList{edit};
        if (plural == "workspaces" || plural == "scenarios")
            add_grant.append("automation.edit");
        QStringList search{"query?", "limit?", "cursor?", "fields?"};
        if (plural == "apps")
            search << "favorite?" << "tag?";
        add("list_" + plural, "Search " + plural + " by name. Use nextCursor to continue. Optional fields: " + info,
            {read}, search, false, false, path, "list");
        add("get_" + noun, "Read by string ID. Optional fields: " + info, {read}, {"id", "fields?"}, false, false, path,
            "get");
        add("add_" + noun, "Create one " + noun + ". Use a draft object. " + info, add_grant, {"draft"}, true, false,
            path, "proposeCreate");
        add("edit_" + noun, "Update only supplied patch fields for this ID. " + info, {read, edit}, {"id", "patch"},
            true, false, path, "proposeUpdate");
        add("remove_" + noun, "Review dependencies and remove this " + noun + " from the catalog only.", {read, remove},
            {"id"}, true, true, path, "proposeRemove");
    };
    collection("app", "apps", "catalog.applications",
               "name, favorite, aliases, tags, path, targetKind, arguments, workingDirectory, defaultLaunchProfile");
    collection("tag", "tags", "catalog.tags", "name (also the ID)");
    collection("filter", "filters", "catalog.savedFilters", "name, query, section, tag, sortMode, sortOrder");
    collection("workspace", "workspaces", "workspaces",
               "name, items (ordered resources with kind application/file/folder/url, applicationId or target, "
               "launchProfile, placement, browserSet, condition, requiresReady). A manual condition is "
               "{\"mode\":\"manual\",\"timeout_seconds\":60}.");
    collection("scenario", "scenarios", "scenarios", "name, steps [{applicationId,delayMs,enabled,launchProfile}]");
    add("assign_tags", "Add tags to the listed app IDs without replacing existing tags.", {"apps.read", "tags.edit"},
        {"ids", "tags"}, true);
    add("undo_removal", "Restore the last eligible app removal in this session.", {"apps.restore"}, {}, true, true);
    add("launch", "Launch a saved ID. Optional array arguments replaces saved arguments once. No shell or elevation.",
        {"launch"}, {"id", "arguments?", "profile?", "newInstance?"}, true);
    add("list_launch_profiles", "List available browser profiles and modes for a card.",
        {"apps.read", "arguments.read"}, {"id"});
    add("get_shortcut", "Read a target shortcut. Supply kind app or scenario.", {"shortcuts.read"}, {"kind", "id"});
    add("set_shortcut", "Review and register a target shortcut for kind app or scenario. An empty sequence removes it.",
        {"shortcuts.edit"}, {"kind", "id", "sequence"}, true, true);
    add("open_folder", "Show the installation folder for a saved application.", {"apps.read", "files.open"}, {"id"},
        true, true);
    add("refresh_availability", "Refresh catalog availability without launching applications.",
        {"apps.read", "discovery"}, {}, true);
    add("discover", "Start a scan. The user reviews new entries in Fora.Deck.", {"discovery"}, {}, true);
    add("discovery_status", "Check scan state and available review candidates.", {"discovery", "apps.read"},
        {"offset?", "limit?", "query?"});
    add("cancel_discovery", "Cancel a scan before it commits.", {"discovery"}, {}, true);
    add("check_workspace", "Check resource availability and placement support without starting a run.",
        {"workspaces.read", "automation.read"}, {"id"});
    add("run_workspace",
        "Run a saved workspace after local preflight. Poll get_run_report with runId. Optional itemId retries one "
        "eligible unaccepted step.",
        {"workspaces.run"}, {"id", "itemId?"}, true);
    add("recheck_tabs", "Recheck the last unconfirmed browser sets without opening or moving windows.",
        {"workspaces.run", "reports"}, {"runId"}, true);
    add("cancel_workspace", "Stop pending steps for this run ID.", {"workspaces.run"}, {"runId"}, true);
    add("get_run_report", "Read the current or last workspace report, without labels, titles or URLs.", {"reports"},
        {"runId?"});
    add("list_run_reports", "Compare up to ten recent completed workspace reports kept in this session.", {"reports"},
        {});
    add("run_scenario", "Start a saved scenario. Query scenario_status for progress.", {"scenarios.run", "launch"},
        {"id"}, true);
    add("cancel_scenario", "Cancel the active scenario matching this ID.", {"scenarios.run"}, {"id"}, true);
    add("scenario_status", "Check current scenario activity and step states.", {"reports"}, {});
    add("login_workspace", "Review automatic workspace playback at sign-in. enabled=false revokes it.",
        {"automation.login", "workspaces.run"}, {"id", "enabled"}, true, true);
    add("get_system_usage", "Current system CPU percent, physical memory in bytes and process count.", {"usage"}, {});
    add("get_running_apps", "Grouped running applications and optional window identifiers.", {"usage", "processes"},
        {"offset?", "limit?", "windows?", "titles?"});
    add("get_usage_history", "Recent in-memory samples, newest first. Gaps are unknown.", {"usage", "history"},
        {"offset?", "limit?", "names?"});
    for (const auto &action : QStringList{"activate", "close", "terminate"})
        add(action + "_window", "Pass a fresh window_id from get_running_apps as windowId. Only one verified target.",
            {"processes", "window." + action}, {"windowId"}, true, action == "terminate");
    add("list_files", "List saved files by name. Request path or tags through fields.", {"files.read"},
        {"offset?", "limit?", "query?", "fields?"});
    add("save_file", "Add a local absolute file path to My files.", {"files.edit"}, {"path"}, true, true);
    add("edit_file", "Change a saved file's tags or favorite status.", {"files.read", "files.edit"},
        {"id", "tags?", "favorite?"}, true);
    add("remove_file", "Forget a saved file without deleting it.", {"files.read", "files.remove"}, {"id"}, true, true);
    add("open_file", "Open a saved file by ID using the desktop.", {"files.read", "files.open"}, {"id"}, true, true);
    add("open_url", "Open an HTTP(S) URL after review.", {"urls.open"}, {"url"}, true, true);
    add("apply_filter", "Show a saved filter in the library.", {"filters.read", "navigate"}, {"id"}, true);
    add("get_settings", "Read selected interface, search and measurement preferences.", {"settings.read"}, {});
    add("set_settings", "Set an allowlisted preference object. Never changes permissions or credentials.",
        {"settings.edit"}, {"values"}, true);
    add("list_plugins", "Read installed plugin IDs and status.", {"plugins.read"}, {});
    add("list_market", "List the currently loaded plugin market without starting a download.", {"plugins.read"},
        {"offset?", "limit?"});
    add("refresh_market", "Request a refresh of the public plugin market. Poll list_market.",
        {"plugins.manage", "plugins.read"}, {}, true, true);
    add("install_plugin", "Review a market plugin ID and install its verified package disabled.",
        {"plugins.manage", "plugins.read"}, {"id"}, true, true);
    add("uninstall_plugin", "Review removal of a verified market package and its files.",
        {"plugins.manage", "plugins.read"}, {"id"}, true, true);
    add("set_plugin", "Request a change to an installed plugin. Trust checks stay in the app.",
        {"plugins.manage", "plugins.read"}, {"id", "enabled"}, true, true);
    add("show",
        "Show library, favorites, running, workspaces, scenarios, my_files, plugins, settings, system_monitor, "
        "tutorial, welcome, library_health, update_settings or focus_search.",
        {"navigate"}, {"section"}, true);
    return result;
}
}

QString profile_identity(const QSettings &settings) {
    return profile_settings::profile_identity(settings);
}

QString model_key(const QString &provider, const QString &model) {
    return "ai/models/" + digest(provider.toUtf8() + '\0' + model.toUtf8());
}

policy permissions(const QSettings &settings, const channel origin) {
    policy access;
    if (settings.property(disable_pending).toBool() || !settings.value("ai/enabled", false).toBool() ||
        settings.value("ai/binding").toString() != profile_identity(settings))
        return access;
    const auto external = origin == channel::mcp;
    access.enabled = settings.value(external ? "ai/mcp" : "ai/cloud", false).toBool();
    const auto list = settings.value(external ? "ai/mcp_grants" : "ai/cloud_grants").toStringList();
    access.grants = QSet<QString>(list.cbegin(), list.cend());
    if (!external)
        access.grants.remove("scenarios.edit");
    access.automatic = settings.value("ai/automatic", false).toBool();
    // Only the configured provider and model are authoritative. MCP clientInfo is self-reported.
    if (!external) {
        const auto mode =
            settings.value(model_key(settings.value("ai/provider").toString(), settings.value("ai/model").toString()))
                .toString();
        if (mode == "automatic" || mode == "manual")
            access.automatic = mode == "automatic";
    }
    return access;
}

const QList<tool> &tools() {
    static const auto entries = registry();
    return entries;
}

const tool *find_tool(const QString &name) {
    const auto found = std::ranges::find(tools(), name, &tool::name);
    return found == tools().cend() ? nullptr : &*found;
}

bool available(const tool &entry, const policy &access) {
    return access.enabled &&
           std::ranges::all_of(entry.permissions, [&](const auto &permission) { return access.allows(permission); });
}

bool valid_identifier(const QString &value) {
    static const QRegularExpression pattern(R"(\A[A-Za-z0-9._-]{1,96}\z)");
    return pattern.match(value).hasMatch();
}

bool contains_secret(const QString &text) {
    // A closing JSON quote is not a value separator. Keep explicit assignments and command-line
    // switches sensitive even when their value happens to be the name of a password tool.
    static const QRegularExpression secret(
        R"(\b(?:sk-[a-zA-Z0-9_-]{10,}|gh[pousr]_[a-zA-Z0-9_]{12,}|github_pat_\w+)|https?://[^/\s@]+@|)"
        R"((?:api[_-]?key|passwd|secret|access[_-]?token|token|authorization|[-/]password|)"
        R"(password(?![ \t]+(?:manager|safe|vault|generator)(?=[\s"'),.]|\z)))"
        R"()(?:["']?\s*[:=]\s*|\s+)["']?[^\s"'&,]+)",
        QRegularExpression::CaseInsensitiveOption);
    return secret.match(text).hasMatch();
}

QString validate(const tool &entry, const QJsonObject &args, const policy &access) {
    if (!available(entry, access))
        return "permission_denied";
    const auto properties = entry.schema.value("properties").toObject();
    for (auto i = args.begin(); i != args.end(); ++i)
        if (!properties.contains(i.key()) || !valid_field(i.value(), properties.value(i.key()).toObject()))
            return "invalid_input";
    for (const auto &required : entry.schema.value("required").toArray())
        if (!args.contains(required.toString()))
            return "invalid_input";
    if (QJsonDocument(args).toJson(QJsonDocument::Compact).size() > plugin_protocol::max_request_size)
        return "invalid_input";
    const auto draft = args.value(args.contains("draft") ? "draft" : "patch").toObject();
    const auto needs = [&](bool condition, const QString &permission) {
        return condition && !access.allows(permission);
    };
    if (needs(args.contains("arguments") || args.contains("profile"), "launch.arguments") ||
        needs(args.value("titles").toBool(), "titles") || needs(args.value("names").toBool(), "processes") ||
        needs(draft.contains("tags") || args.contains("tags"), "tags.edit") ||
        needs(args.contains("tag"), "tags.read") ||
        needs(draft.contains("path") || draft.contains("targetKind") || draft.contains("arguments") ||
                  draft.contains("workingDirectory") || draft.contains("defaultLaunchProfile"),
              "targets.edit") ||
        needs(draft.contains("steps") || draft.contains("items"), "automation.edit") ||
        needs(args.contains("itemId"), "automation.read") ||
        needs(args.contains("kind") && args.value("kind") == "app", "apps.read") ||
        needs(args.contains("kind") && args.value("kind") == "scenario", "scenarios.read"))
        return "permission_denied";
    return {};
}

QJsonArray descriptors(const policy &access) {
    QJsonArray result;
    bool mutations = false;
    for (const auto &entry : tools()) {
        if (!available(entry, access))
            continue;
        auto input = entry.schema;
        auto description = entry.purpose;
        if (entry.write) {
            mutations = true;
            auto props = input.value("properties").toObject();
            props.insert("requestId", QJsonObject{{"type", "string"}, {"pattern", "^[A-Za-z0-9._-]{1,96}$"}});
            auto required = input.value("required").toArray();
            required.append("requestId");
            input.insert("properties", props);
            input.insert("required", required);
            description += " Supply a unique requestId. For a retry keep both ID and arguments unchanged. Poll "
                           "foradeck_request_status if pending.";
        }
        result.append(QJsonObject{{"name", entry.name}, {"description", description}, {"inputSchema", input}});
    }
    if (mutations)
        for (const auto &action : QStringList{"request_status", "cancel_request"})
            result.append(QJsonObject{
                {"name", "foradeck_" + action},
                {"description",
                 action == "request_status"
                     ? "Get the result of a previous request without repeating it."
                     : "Cancel a pending approval or uncommitted operation. Does not undo completed effects."},
                {"inputSchema", schema({"requestId"})}});
    return result;
}
}
