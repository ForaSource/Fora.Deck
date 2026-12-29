#include <algorithm>
#include <cstdio>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QUuid>

#include "PluginApi.h"
#include "PluginMcp.h"
#include "PluginPackage.h"
#include "PluginProtocol.h"

#ifdef Q_OS_WIN
#include <fcntl.h>

#include <io.h>
#endif

namespace {
using namespace foradeck;
const QString modern_version = QStringLiteral("2026-07-28");
const QStringList legacy_versions{"2025-11-25", "2025-06-18"};
const QString protocol_key = QStringLiteral("io.modelcontextprotocol/protocolVersion");
const QString capabilities_key = QStringLiteral("io.modelcontextprotocol/clientCapabilities");
const QJsonObject capabilities{{"tools", QJsonObject{}}, {"resources", QJsonObject{}}};

QJsonObject server_info() {
    return {{"name", "foradeck"}, {"version", QCoreApplication::applicationVersion()}};
}

QByteArray json(const QJsonObject &object) {
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QJsonObject error(const QJsonValue &id, int code, const QString &message, const QJsonObject &data = {}) {
    QJsonObject issue{{"code", code}, {"message", message}};
    if (!data.isEmpty())
        issue.insert("data", data);
    return {{"jsonrpc", "2.0"}, {"id", id}, {"error", issue}};
}

QJsonObject content(const QString &text, const QJsonObject &data = {}, bool failed = false) {
    QJsonObject result{{"content", QJsonArray{QJsonObject{{"type", "text"}, {"text", text}}}}, {"isError", failed}};
    if (!data.isEmpty())
        result.insert("structuredContent", data);
    return result;
}

QJsonObject tool_result(const QJsonObject &data, bool failed = false) {
    return content(QString::fromUtf8(json(data)), data, failed);
}

QJsonObject tool_error(const QString &reason) {
    return tool_result({{"code", "invalid_input"}, {"reason", reason}}, true);
}

// Each argument is a required JSON object. The same names drive discovery and dispatch.
struct tool {
    QString name;
    QString description;
    QStringList arguments;
};

const QList<tool> tools{
    {"foradeck_describe", "List API features, UI regions, slots, controls and limits. No profile data.", {}},
    {"foradeck_guide", "Read the standalone plugin authoring manual with examples and the C++ SDK.", {}},
    {"foradeck_validate_ui",
     "Check a ui.publish changes object (theme, layouts, panel, pages) without applying it.",
     {"changes"}},
    {"foradeck_validate_manifest",
     "Check an API v1 manifest against this host. No loading or installation.",
     {"manifest"}},
    {"foradeck_create_plugin",
     "Return manifest.json and main.js for a static JS starter from a manifest and ui.publish changes. No files are "
     "written. Add event handlers for interactive controls.",
     {"manifest", "changes"}},
};

QJsonArray list_tools() {
    QJsonArray result;
    for (const auto &entry : tools) {
        QJsonObject properties;
        for (const auto &arg : entry.arguments)
            properties.insert(arg, QJsonObject{{"type", "object"}});
        const QJsonObject schema{{"type", "object"},
                                 {"properties", properties},
                                 {"required", QJsonArray::fromStringList(entry.arguments)},
                                 {"additionalProperties", false}};
        const QJsonObject hints{
            {"readOnlyHint", true}, {"destructiveHint", false}, {"idempotentHint", true}, {"openWorldHint", false}};
        result.append(QJsonObject{
            {"name", entry.name}, {"description", entry.description}, {"inputSchema", schema}, {"annotations", hints}});
    }
    return result;
}

// Client-supplied URIs are compared only to these identifiers, never interpreted as paths.
struct resource {
    QString uri;
    QString name;
    QString mime;
    QString path;
};
const QList<resource> resources{
    {"foradeck://plugins/guide", "Plugin authoring manual", "text/markdown", ":/authoring/docs/plugin-authoring.md"},
    {"foradeck://plugins/sdk", "Native SDK header", "text/plain", ":/authoring/sdk/foradeck/plugin_v1.h"},
    {"foradeck://plugins/api", "Plugin API capabilities", "application/json", {}},
};

QString resource_text(const resource &entry) {
    if (entry.path.isEmpty())
        return QString::fromUtf8(json(plugin_api::describe()));
    QFile file(entry.path);
    return file.open(QIODevice::ReadOnly) ? QString::fromUtf8(file.readAll()) : QString{};
}

QJsonObject call_tool(const tool &entry, const QJsonObject &args) {
    if (args.size() != entry.arguments.size())
        return tool_error("Provide exactly the arguments in inputSchema.");
    for (const auto &key : entry.arguments)
        if (!args.value(key).isObject())
            return tool_error("Expected an object for " + key + ".");
    if (entry.name == "foradeck_describe")
        return tool_result(plugin_api::describe());
    if (entry.name == "foradeck_guide") {
        const auto guide = resource_text(resources.first());
        return guide.isEmpty() ? tool_error("Manual unavailable.") : content(guide);
    }
    const auto changes = args.value("changes").toObject();
    if (args.contains("changes")) {
        const auto problem = plugin_api::validate_ui(changes);
        if (!problem.isEmpty())
            return tool_result(problem, true);
    }
    if (!args.contains("manifest"))
        return tool_result({{"valid", true}});
    const auto manifest = args.value("manifest").toObject();
    const auto bytes = json(manifest);
    const auto package = parse_plugin_manifest(bytes);
    if (!package.error.isEmpty())
        return tool_error(package.error);
    if (entry.name == "foradeck_validate_manifest")
        return tool_result({{"valid", true},
                            {"entry", plugin_entry_name(package.kind)},
                            {"native", package.kind == plugin_kind::native}});
    if (package.kind != plugin_kind::javascript)
        return tool_error("Only JavaScript starter files can be generated.");
    static const QStringList keys{"id",         "kind",          "name",    "name_ru",    "icon",
                                  "theme_name", "theme_name_ru", "version", "api_version"};
    for (auto it = manifest.begin(); it != manifest.end(); ++it)
        if (!keys.contains(it.key()))
            return tool_error("Unknown JavaScript manifest field. Permissions are granted in the desktop app.");
    // Only validated JSON is substituted. No source, expressions or callbacks are accepted.
    const auto script =
        QStringLiteral("foradeck.ui.publish(") + QString::fromUtf8(json(changes)) + QStringLiteral(");\n");
    const QJsonObject files{{"manifest.json", QString::fromUtf8(bytes)}, {"main.js", script}};
    return tool_result({{"files", files}});
}

class McpSession {
    enum class phase { initial, initializing, ready };
    phase legacy = phase::initial;
    QString connection;
    QLocalSocket client;
    bool connected = false;

    QJsonObject exchange(const QString &name, const QJsonObject &args) {
        const QJsonObject unavailable{{"code", "connection_unavailable"}};
        if (connection.isEmpty())
            return unavailable;
        if (!connected) {
            client.setReadBufferSize(plugin_protocol::max_frame_size + 1);
            client.connectToServer("foradeck-ai-" + connection);
            if (!client.waitForConnected(2000))
                return unavailable;
            connected = true;
        }
        // Never silently switch to another profile or replay an uncertain write after a disconnect.
        if (client.state() != QLocalSocket::ConnectedState)
            return unavailable;
        const auto correlation = QUuid::createUuid().toString(QUuid::Id128);
        const auto bytes = json({{"id", correlation}, {"name", name}, {"arguments", args}}) + '\n';
        QDeadlineTimer deadline(45000);
        if (bytes.size() > plugin_protocol::max_request_size || client.write(bytes) != bytes.size())
            return unavailable;
        while (client.bytesToWrite() && !deadline.hasExpired())
            if (!client.waitForBytesWritten(static_cast<int>(deadline.remainingTime())))
                break;
        while (!client.canReadLine() && !deadline.hasExpired() &&
               client.bytesAvailable() <= plugin_protocol::max_frame_size)
            if (!client.waitForReadyRead(static_cast<int>(deadline.remainingTime())))
                break;
        if (client.canReadLine() && client.bytesAvailable() <= plugin_protocol::max_frame_size) {
            const auto response = QJsonDocument::fromJson(client.readLine()).object();
            if (response.value("id") == correlation && response.value("result").isObject())
                return response.value("result").toObject();
        }
        client.abort();
        return args.contains("requestId") ? QJsonObject{{"code", "unconfirmed"}} : unavailable;
    }

public:
    explicit McpSession(const QString &connection) : connection(connection) {}

    QJsonObject handle(const QByteArray &line) {
        QJsonParseError parse;
        const auto doc = QJsonDocument::fromJson(line, &parse);
        if (parse.error != QJsonParseError::NoError || !line.isValidUtf8())
            return error(QJsonValue::Null, -32700, "Parse error");
        const auto message = doc.object();
        const auto id = message.value("id");
        const auto method = message.value("method").toString();
        if (message.value("jsonrpc") != "2.0" || method.isEmpty() || message.contains("result") ||
            message.contains("error") ||
            (!id.isUndefined() && !id.isString() && (!id.isDouble() || id.toInteger(0) != id.toInteger(1))))
            return error(QJsonValue::Null, -32600, "Invalid Request");
        if (id.isUndefined()) {
            if (method == "notifications/initialized" && legacy == phase::initializing &&
                (!message.contains("params") || message.value("params").isObject()))
                legacy = phase::ready;
            return {};
        }
        const auto bad_params = [&] { return error(id, -32602, "Invalid params"); };
        if (message.contains("params") && !message.value("params").isObject())
            return bad_params();
        auto params = message.value("params").toObject();
        const auto meta = params.take("_meta");
        if (!meta.isUndefined() && !meta.isObject())
            return bad_params();
        const auto fields = meta.toObject();
        const auto version = fields.value(protocol_key);
        const bool modern = !version.isUndefined() || fields.contains(capabilities_key) || method == "server/discover";
        const auto success = [&](QJsonObject result) {
            if (modern) {
                result.insert("resultType", "complete");
                result.insert("_meta", QJsonObject{{"io.modelcontextprotocol/serverInfo", server_info()}});
            }
            return QJsonObject{{"jsonrpc", "2.0"}, {"id", id}, {"result", result}};
        };
        if (modern) {
            if (!version.isString() || !fields.value(capabilities_key).isObject())
                return bad_params();
            if (version != modern_version)
                return error(id, -32022, "Unsupported protocol version",
                             {{"supported", QJsonArray{modern_version}}, {"requested", version}});
            if (method == "server/discover")
                return success({{"supportedVersions", QJsonArray{modern_version}}, {"capabilities", capabilities}});
        } else if (method == "initialize") {
            const auto requested = params.value("protocolVersion").toString();
            const auto client_info = params.value("clientInfo").toObject();
            if (legacy != phase::initial || requested.isEmpty() || !params.value("capabilities").isObject() ||
                !client_info.value("name").isString() || !client_info.value("version").isString())
                return bad_params();
            legacy = phase::initializing;
            return success(
                {{"protocolVersion", legacy_versions.contains(requested) ? requested : legacy_versions.first()},
                 {"serverInfo", server_info()},
                 {"capabilities", capabilities}});
        } else if (legacy != phase::ready && method != "ping") {
            return bad_params();
        }
        if (method == "ping")
            return success({});
        if (method == "tools/list" || method == "resources/list" || method == "resources/templates/list") {
            if (params.contains("cursor"))
                return bad_params();
            if (method == "tools/list") {
                auto result = list_tools();
                if (!connection.isEmpty()) {
                    const auto reply = exchange("tools/list", {});
                    if (!reply.value("tools").isArray())
                        return error(id, -32001, "Desktop connection unavailable or declined");
                    for (const auto &item : reply.value("tools").toArray())
                        result.append(item);
                }
                return success({{"tools", result}});
            }
            if (method == "resources/templates/list")
                return success({{"resourceTemplates", QJsonArray{}}});
            QJsonArray items;
            for (const auto &entry : resources)
                items.append(QJsonObject{{"uri", entry.uri}, {"name", entry.name}, {"mimeType", entry.mime}});
            return success({{"resources", items}});
        }
        if (method == "resources/read") {
            const auto entry = std::ranges::find(resources, params.value("uri").toString(), &resource::uri);
            if (entry == resources.cend())
                return error(id, -32602, "Resource not found");
            const auto text = resource_text(*entry);
            if (text.isEmpty())
                return error(id, -32603, "Resource unavailable");
            const QJsonObject item{{"uri", entry->uri}, {"mimeType", entry->mime}, {"text", text}};
            return success({{"contents", QJsonArray{item}}});
        }
        if (method == "tools/call") {
            const auto entry = std::ranges::find(tools, params.value("name").toString(), &tool::name);
            if (params.contains("arguments") && !params.value("arguments").isObject())
                return bad_params();
            if (entry == tools.cend()) {
                const auto name = params.value("name").toString();
                if (connection.isEmpty() || !name.startsWith("foradeck_") || name.size() > 80)
                    return bad_params();
                const auto reply = exchange(name, params.value("arguments").toObject());
                return success(foradeck::detail::desktop_tool_result(reply));
            }
            return success(call_tool(*entry, params.value("arguments").toObject()));
        }
        return error(id, -32601, "Method not found");
    }
};
}

QJsonObject foradeck::detail::desktop_tool_result(const QJsonObject &reply) {
    const auto status = reply.value("status").toString();
    const auto failed = reply.contains("code") || status == "failed" || status == "denied" || status == "stale";
    return tool_result(reply, failed);
}

int foradeck::run_plugin_mcp(const QString &connection) {
#ifdef Q_OS_WIN
    if (_setmode(_fileno(stdin), _O_BINARY) == -1 || _setmode(_fileno(stdout), _O_BINARY) == -1)
        return 1;
#endif
    McpSession session(connection);
    QByteArray line;
    bool oversized = false;
    for (;;) {
        const auto next = std::getc(stdin);
        if (next == EOF)
            return std::ferror(stdin) ? 1 : 0;
        if (next != '\n') {
            // Drain an oversized line completely, so its tail can never become a second command.
            if (line.size() == plugin_protocol::max_request_size)
                oversized = true;
            else
                line.append(static_cast<char>(next));
            continue;
        }
        const auto response = oversized ? error(QJsonValue::Null, -32600, "Request too large") : session.handle(line);
        line.clear();
        oversized = false;
        if (response.isEmpty())
            continue;
        const auto output = json(response) + '\n';
        const auto size = static_cast<size_t>(output.size());
        if (std::fwrite(output.constData(), 1, size, stdout) != size || std::fflush(stdout) != 0)
            return 1;
    }
}
