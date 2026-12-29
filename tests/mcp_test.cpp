#include <QBuffer>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest>

#include "PluginMcp.h"
#include "PluginProtocol.h"

namespace {
QByteArray frame(const QJsonObject &message) {
    return QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n';
}

QByteArray request(int id, const QString &method, const QJsonObject &params = {}) {
    return frame({{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}});
}

QByteArray initialize() {
    return request(1, "initialize",
                   {{"protocolVersion", "2025-11-25"},
                    {"capabilities", QJsonObject{}},
                    {"clientInfo", QJsonObject{{"name", "test"}, {"version", "1"}}}}) +
           frame({{"jsonrpc", "2.0"}, {"method", "notifications/initialized"}});
}

QByteArray call(int id, const QString &name, const QJsonObject &args = {}) {
    return request(id, "tools/call", {{"name", name}, {"arguments", args}});
}

int error_code(const QJsonObject &reply) {
    return reply.value("error").toObject().value("code").toInt();
}

QJsonObject result(const QJsonObject &reply) {
    return reply.value("result").toObject();
}
}

class McpTest final : public QObject {
    Q_OBJECT
    QList<QJsonObject> replies;

    void exchange(const QByteArray &input, const QStringList &arguments = {"--mcp"}, int expected_exit = 0) {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QProcess process;
        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert("LOCALAPPDATA", directory.path());
        environment.insert("XDG_DATA_HOME", directory.path());
        environment.insert("HOME", directory.path());
        process.setProcessEnvironment(environment);
        process.setWorkingDirectory(directory.path());
        process.start(QString::fromUtf8(FORADECK_BINARY), arguments);
        QVERIFY2(process.waitForStarted(), qPrintable(process.errorString()));
        QCOMPARE(process.write(input), input.size());
        process.closeWriteChannel();
        QVERIFY2(process.waitForFinished(8000), qPrintable(process.errorString()));
        QCOMPARE(process.exitStatus(), QProcess::NormalExit);
        QCOMPARE(process.exitCode(), expected_exit);
        QVERIFY(!QFileInfo::exists(directory.filePath("Fora.Deck")));
        replies.clear();
        auto lines = process.readAllStandardOutput().split('\n');
        QVERIFY(lines.takeLast().isEmpty());
        for (const auto &line : lines) {
            const auto response = QJsonDocument::fromJson(line).object();
            QCOMPARE(response.value("jsonrpc").toString(), "2.0");
            QVERIFY(response.contains("id"));
            QVERIFY(response.contains("result") != response.contains("error"));
            replies.append(response);
        }
    }

private slots:
    void connected_actions_preserve_status_and_mark_failures() {
        for (const auto &status : QStringList{"failed", "denied", "stale", "accepted", "pending", "cancelled"}) {
            QJsonObject reply{{"status", status}};
            const auto result = foradeck::detail::desktop_tool_result(reply);
            const bool failed = status == "failed" || status == "denied" || status == "stale";
            QCOMPARE(result.value("isError"), failed);
            QCOMPARE(result.value("structuredContent").toObject(), reply);
            reply.insert("code", "operation_failed");
            QVERIFY(foradeck::detail::desktop_tool_result(reply).value("isError").toBool());
        }
    }

    void rejects_mixed_desktop_commands() {
        exchange({}, {"--mcp", "--check-startup"}, 2);
        QVERIFY(replies.isEmpty());
    }

    void discovery_and_per_request_metadata() {
        QJsonObject meta{{"io.modelcontextprotocol/protocolVersion", "2026-07-28"},
                         {"io.modelcontextprotocol/clientCapabilities", QJsonObject{}}};
        auto input = request(1, "server/discover", {{"_meta", meta}}) + request(2, "tools/list", {{"_meta", meta}});
        meta["io.modelcontextprotocol/protocolVersion"] = "2099-01-01";
        input += request(3, "tools/list", {{"_meta", meta}}) + request(4, "tools/list");
        exchange(input);
        QCOMPARE(replies.size(), 4);
        QVERIFY(result(replies[0]).value("supportedVersions").toArray().contains("2026-07-28"));
        QCOMPARE(result(replies[1]).value("resultType").toString(), "complete");
        QVERIFY(!result(replies[1]).value("tools").toArray().isEmpty());
        QCOMPARE(error_code(replies[2]), -32022);
        QCOMPARE(error_code(replies[3]), -32602);
    }

    void handshake_resources_and_validation() {
        const QJsonObject invalid{
            {"panel", QJsonObject{{"title", "Bad"}, {"elements", QJsonArray{QJsonObject{{"type", "html"}}}}}}};
        const QJsonObject manifest{
            {"id", "sample.test"}, {"version", "1"}, {"name", "Пример"}, {"kind", "js"}, {"api_version", 1}};
        const QJsonObject valid{{"layouts", QJsonObject{{"library", QJsonObject{{"spacing", 0}}}}}};
        exchange(initialize() + request(2, "tools/list") + call(3, "foradeck_describe") +
                 call(4, "foradeck_validate_ui", {{"changes", invalid}}) +
                 call(5, "foradeck_validate_ui", {{"changes", valid}}) +
                 call(6, "foradeck_validate_manifest", {{"manifest", manifest}}) +
                 call(7, "foradeck_create_plugin", {{"manifest", manifest}, {"changes", valid}}) +
                 request(8, "resources/list") + request(9, "resources/read", {{"uri", "foradeck://plugins/guide"}}) +
                 request(10, "resources/read", {{"uri", "file:///foradeck.db"}}) +
                 call(11, "foradeck_validate_ui", {{"changes", valid}, {"source", "anything"}}) +
                 call(12, "foradeck_launch") + request(13, "not/a/method"));
        QCOMPARE(replies.size(), 13);
        for (qsizetype i = 0; i < replies.size(); ++i)
            QCOMPARE(replies[i].value("id").toInt(), i + 1);
        QCOMPARE(result(replies[0]).value("protocolVersion").toString(), "2025-11-25");
        const auto tools = result(replies[1]).value("tools").toArray();
        QVERIFY(!tools.isEmpty());
        for (const auto &entry : tools) {
            const auto tool = entry.toObject();
            QVERIFY(tool.value("annotations").toObject().value("readOnlyHint").toBool());
            QCOMPARE(tool.value("inputSchema").toObject().value("additionalProperties"), QJsonValue(false));
        }
        const auto data = [&](int index) { return result(replies[index]).value("structuredContent").toObject(); };
        QVERIFY(!data(2).contains("grants"));
        QVERIFY(data(2).value("regions").toObject().contains("library"));
        QVERIFY(data(2).value("features").toArray().contains("ui.pages"));
        QVERIFY(data(2).value("features").toArray().contains("ui.pages.icon"));
        QVERIFY(data(2).value("features").toArray().contains("manifest.icon"));
        QCOMPARE(data(2).value("limits").toObject().value("pages").toInt(), 8);
        QCOMPARE(data(2).value("limits").toObject().value("iconBytes").toInt(), 32 * 1024);
        QCOMPARE(data(2).value("limits").toObject().value("iconSize").toInt(), 256);
        QVERIFY(result(replies[3]).value("isError").toBool());
        QCOMPARE(data(3).value("path").toString(), "panel.elements[0]");
        QVERIFY(data(4).value("valid").toBool());
        QVERIFY(data(5).value("valid").toBool());
        const auto files = data(6).value("files").toObject();
        QCOMPARE(QJsonDocument::fromJson(files.value("manifest.json").toString().toUtf8()).object(), manifest);
        QVERIFY(!files.value("main.js").toString().isEmpty());
        QVERIFY(!result(replies[7]).value("resources").toArray().isEmpty());
        const auto guide = result(replies[8]).value("contents").toArray().first().toObject();
        QCOMPARE(guide.value("mimeType").toString(), "text/markdown");
        QVERIFY(guide.value("text").toString().contains("foradeck.ui"));
        QCOMPARE(error_code(replies[9]), -32602);
        QVERIFY(result(replies[10]).value("isError").toBool());
        QCOMPARE(error_code(replies[11]), -32602);
        QCOMPARE(error_code(replies[12]), -32601);
    }

    void sidebar_pages_in_validation_and_starters() {
        const QJsonObject manifest{
            {"id", "sample.test"}, {"version", "1"}, {"name", "Example"}, {"kind", "js"}, {"api_version", 1}};
        const QJsonObject button{{"type", "button"}, {"id", "refresh"}, {"text", "Refresh"}};
        const QJsonObject page{{"title", "Tasks"}, {"elements", QJsonArray{button}}};
        const QJsonObject changes{{"panel", page}, {"pages", QJsonObject{{"tasks", page}, {"old", QJsonValue::Null}}}};
        QJsonObject replacement;
        QJsonObject too_many;
        QJsonObject too_many_removals;
        for (int i = 0; i < 8; ++i) {
            const auto added = "new-" + QString::number(i);
            const auto removed = "old-" + QString::number(i);
            replacement.insert(added, page);
            replacement.insert(removed, QJsonValue::Null);
            too_many.insert(added, page);
            too_many_removals.insert(removed, QJsonValue::Null);
        }
        too_many.insert("extra", page);
        too_many_removals.insert("extra", QJsonValue::Null);
        const auto validate = [&](int id, const QJsonObject &pages) {
            return call(id, "foradeck_validate_ui", {{"changes", QJsonObject{{"panel", page}, {"pages", pages}}}});
        };
        auto duplicate = page;
        duplicate["elements"] = QJsonArray{button, button};
        exchange(initialize() + call(2, "foradeck_create_plugin", {{"manifest", manifest}, {"changes", changes}}) +
                 validate(3, replacement) + validate(4, too_many) + validate(5, too_many_removals) + validate(6, {}) +
                 validate(7, {{"bad/id", QJsonValue::Null}}) + validate(8, {{"tasks", duplicate}}));
        QCOMPARE(replies.size(), 8);
        const auto data = [&](int index) { return result(replies[index]).value("structuredContent").toObject(); };
        const auto script = data(1).value("files").toObject().value("main.js").toString().toUtf8();
        QCOMPARE(script, "foradeck.ui.publish(" + QJsonDocument(changes).toJson(QJsonDocument::Compact) + ");\n");
        QVERIFY(data(2).value("valid").toBool());
        for (int i = 3; i <= 7; ++i) {
            QVERIFY(result(replies[i]).value("isError").toBool());
            QCOMPARE(data(i).value("path").toString(), i == 7 ? "pages.tasks.elements[1]" : "pages");
        }
    }

    void manifest_and_page_icons_in_validation_and_starters() {
        const auto icon = [](Qt::GlobalColor color) {
            QImage image(16, 16, QImage::Format_ARGB32);
            image.fill(color);
            QBuffer buffer;
            if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG"))
                return QString{};
            return QStringLiteral("data:image/png;base64,") + QString::fromLatin1(buffer.data().toBase64());
        };
        const QJsonObject manifest{{"id", "sample.test"}, {"version", "1"},   {"name", "Example"},
                                   {"kind", "js"},        {"api_version", 1}, {"icon", icon(Qt::blue)}};
        const QJsonObject page{{"title", "Tasks"},
                               {"icon", icon(Qt::green)},
                               {"elements", QJsonArray{QJsonObject{{"type", "label"}, {"text", "Tasks"}}}}};
        const QJsonObject changes{{"pages", QJsonObject{{"tasks", page}}}};
        auto bad_manifest = manifest;
        bad_manifest["icon"] = "icon.png";
        auto bad_page = page;
        bad_page["icon"] = "data:image/png;base64,YQ==";
        const QJsonObject bad_changes{{"pages", QJsonObject{{"tasks", bad_page}}}};
        exchange(initialize() + call(2, "foradeck_validate_manifest", {{"manifest", manifest}}) +
                 call(3, "foradeck_validate_ui", {{"changes", changes}}) +
                 call(4, "foradeck_create_plugin", {{"manifest", manifest}, {"changes", changes}}) +
                 call(5, "foradeck_validate_manifest", {{"manifest", bad_manifest}}) +
                 call(6, "foradeck_validate_ui", {{"changes", bad_changes}}) +
                 call(7, "foradeck_validate_ui", {{"changes", QJsonObject{{"panel", page}}}}));
        QCOMPARE(replies.size(), 7);
        const auto data = [&](int index) { return result(replies[index]).value("structuredContent").toObject(); };
        QVERIFY(data(1).value("valid").toBool());
        QVERIFY(data(2).value("valid").toBool());
        const auto files = data(3).value("files").toObject();
        QCOMPARE(QJsonDocument::fromJson(files.value("manifest.json").toString().toUtf8()).object(), manifest);
        QCOMPARE(files.value("main.js").toString().toUtf8(),
                 "foradeck.ui.publish(" + QJsonDocument(changes).toJson(QJsonDocument::Compact) + ");\n");
        QVERIFY(result(replies[4]).value("isError").toBool());
        QVERIFY(result(replies[5]).value("isError").toBool());
        QCOMPARE(data(5).value("path").toString(), "pages.tasks.icon");
        QVERIFY(result(replies[6]).value("isError").toBool());
    }

    void page_layout_discovery_validation_and_starter() {
        const QJsonObject manifest{
            {"id", "sample.test"}, {"version", "1"}, {"name", "Example"}, {"kind", "js"}, {"api_version", 1}};
        const QJsonObject grid{{"columns", 4}, {"minColumnWidth", 160}, {"gap", 4},
                               {"padding", 0}, {"maxWidth", 1920},      {"actions", "row"}};
        const QJsonArray rows{
            QJsonObject{{"type", "heading"}, {"text", "Today"}, {"align", "center"}},
            QJsonObject{
                {"type", "stat"}, {"text", "In progress"}, {"value", "3"}, {"icon", "list"}, {"tone", "accent"}},
            QJsonObject{{"type", "card"},
                        {"title", "Archive"},
                        {"monogram", "ABC"},
                        {"tone", "#439AE0"},
                        {"value", "arc"},
                        {"valueIcon", "keyboard"}},
            QJsonObject{{"type", "card"},
                        {"id", "task"},
                        {"title", "Review"},
                        {"text", "Step 1\nStep 2"},
                        {"value", "1/2"},
                        {"badge", "Draft"},
                        {"tone", "neutral"},
                        {"icon", "app"},
                        {"action", "Continue"},
                        {"enabled", false}},
            QJsonObject{{"type", "notice"}, {"text", "Saved\nJust now"}, {"tone", "success"}, {"icon", "save"}},
            QJsonObject{{"type", "label"}, {"text", "Page 1"}, {"align", "right"}, {"muted", true}},
            QJsonObject{{"type", "button"},
                        {"id", "prev"},
                        {"text", "Previous"},
                        {"variant", "quiet"},
                        {"icon", "chevron_left"}}};
        const QJsonObject page{{"title", "Tasks"},
                               {"subtitle", "Tasks for today\nAcross all projects"},
                               {"badge", "New"},
                               {"layout", grid},
                               {"elements", rows}};
        const QJsonObject changes{{"pages", QJsonObject{{"tasks", page}}}};
        exchange(initialize() + call(2, "foradeck_describe") + call(3, "foradeck_validate_ui", {{"changes", changes}}) +
                 call(4, "foradeck_create_plugin", {{"manifest", manifest}, {"changes", changes}}));
        QCOMPARE(replies.size(), 4);
        const auto data = [&](int index) { return result(replies[index]).value("structuredContent").toObject(); };
        const auto api = data(1);
        QVERIFY(api.value("features").toArray().contains("ui.pages.layout"));
        QVERIFY(!api.value("elements").toArray().contains("card"));
        const auto layout = api.value("pageLayout").toObject();
        QCOMPARE(layout.value("columns").toArray(), QJsonArray({1, 4}));
        QCOMPARE(layout.value("minColumnWidth").toArray(), QJsonArray({160, 480}));
        QVERIFY(layout.value("elements").toArray().contains("card"));
        QVERIFY(layout.value("actions").toArray().contains("stack"));
        QVERIFY(layout.value("icons").toArray().contains("chevron_left"));
        QVERIFY(layout.value("tones").toArray().contains("warning"));
        QCOMPARE(layout.value("toneColor").toString(), "#RRGGBB");
        QVERIFY(layout.value("variants").toArray().contains("primary"));
        QVERIFY(layout.value("align").toArray().contains("center"));
        QVERIFY(data(2).value("valid").toBool());
        const auto script = data(3).value("files").toObject().value("main.js").toString().toUtf8();
        QCOMPARE(script, "foradeck.ui.publish(" + QJsonDocument(changes).toJson(QJsonDocument::Compact) + ");\n");
    }

    void rejects_unsupported_page_fields_and_panel_extensions() {
        auto input = initialize();
        QStringList paths;
        const auto reject = [&](QJsonObject fields, const QString &path, bool panel = false) {
            fields.insert("title", "Tasks");
            if (!fields.contains("elements"))
                fields.insert("elements", QJsonArray{QJsonObject{{"type", "separator"}}});
            const auto changes =
                panel ? QJsonObject{{"panel", fields}} : QJsonObject{{"pages", QJsonObject{{"tasks", fields}}}};
            paths.append((panel ? "panel" : "pages.tasks") + path);
            input += call(static_cast<int>(paths.size()) + 1, "foradeck_validate_ui", {{"changes", changes}});
        };
        reject({{"subtitle", QString(301, 'S')}}, ".subtitle");
        reject({{"badge", "First\nSecond"}}, ".badge");
        reject({{"layout", QJsonObject{}}}, ".layout");
        reject({{"layout", QJsonObject{{"style", "custom"}}}}, ".layout");
        const QJsonObject invalid{{"columns", 1.5}, {"minColumnWidth", 159}, {"gap", 33},
                                  {"padding", -1},  {"maxWidth", 1921},      {"actions", "grid"}};
        for (auto it = invalid.begin(); it != invalid.end(); ++it)
            reject({{"layout", QJsonObject{{it.key(), it.value()}}}}, ".layout." + it.key());
        const QJsonArray invalid_rows{
            QJsonObject{{"type", "card"}, {"title", "Task"}, {"action", "Open"}},
            QJsonObject{{"type", "card"}, {"title", "Task"}, {"id", "task"}, {"enabled", true}},
            QJsonObject{{"type", "card"}, {"title", "Task"}, {"icon", "app"}, {"monogram", "A"}},
            QJsonObject{{"type", "card"}, {"title", "Task"}, {"monogram", "ABCD"}},
            QJsonObject{{"type", "card"}, {"title", "Task"}, {"valueIcon", "keyboard"}},
            QJsonObject{{"type", "card"}, {"title", QString(161, 'T')}},
            QJsonObject{{"type", "stat"}, {"text", "Count"}, {"value", 42}},
            QJsonObject{{"type", "notice"}, {"text", "Done"}, {"tone", "danger"}},
            QJsonObject{{"type", "card"}, {"title", "Test"}, {"tone", "#123456; margin:0"}},
            QJsonObject{{"type", "notice"}, {"text", "Done"}, {"icon", "icon.png"}},
            QJsonObject{{"type", "heading"}, {"text", "Today"}, {"align", "start"}},
            QJsonObject{{"type", "button"}, {"text", "Open"}, {"id", "open"}, {"variant", "warning"}},
            QJsonObject{{"type", "checkbox"}, {"text", "Done"}, {"id", "done"}, {"value", false}, {"icon", "app"}}};
        for (const auto &row : invalid_rows)
            reject({{"elements", QJsonArray{row}}}, ".elements[0]");
        const QJsonObject card{{"type", "card"}, {"id", "task"}, {"title", "Task"}};
        const QJsonObject button{{"type", "button"}, {"id", "task"}, {"text", "Open"}, {"variant", "primary"}};
        reject({{"elements", QJsonArray{card, button}}}, ".elements[1]");
        reject({{"layout", QJsonObject{{"actions", "row"}}}}, {}, true);
        reject({{"elements", QJsonArray{card}}}, ".elements[0]", true);
        reject({{"elements", QJsonArray{button}}}, ".elements[0]", true);
        exchange(input);
        QCOMPARE(replies.size(), paths.size() + 1);
        for (qsizetype i = 0; i < paths.size(); ++i) {
            const auto reply = result(replies.at(i + 1));
            QVERIFY2(reply.value("isError").toBool(), qPrintable(paths.at(i)));
            QCOMPARE(reply.value("structuredContent").toObject().value("path").toString(), paths.at(i));
        }
    }

    void rejects_bad_frames_and_recovers_on_the_next_line() {
        exchange(initialize() + QByteArray("not_json\r\n[]\n") +
                 QByteArray(plugin_protocol::max_request_size + 1, ' ') + request(2, "ping") +
                 frame({{"jsonrpc", "2.0"}, {"method", "notifications/cancelled"}}) +
                 frame({{"jsonrpc", "2.0"}, {"id", "healthy"}, {"method", "ping"}}));
        QCOMPARE(replies.size(), 5);
        QCOMPARE(error_code(replies[1]), -32700);
        QCOMPARE(error_code(replies[2]), -32600);
        QCOMPARE(error_code(replies[3]), -32600);
        QCOMPARE(replies[4].value("id").toString(), "healthy");
        QVERIFY(replies[4].contains("result"));
    }

    void manual_and_native_sdk_match() {
        exchange(initialize() + call(2, "foradeck_guide") +
                 request(3, "resources/read", {{"uri", "foradeck://plugins/sdk"}}));
        QCOMPARE(replies.size(), 3);
        auto guide = result(replies[1]).value("content").toArray().first().toObject().value("text").toString();
        auto header = result(replies[2]).value("contents").toArray().first().toObject().value("text").toString();
        QVERIFY(!header.isEmpty());
        QVERIFY(guide.replace("\r\n", "\n").contains(header.replace("\r\n", "\n")));
    }

    void refuses_oversized_manifests_and_unsupported_starters() {
        QJsonObject manifest{
            {"id", "sample.test"}, {"version", "1"}, {"name", "Example"}, {"kind", "js"}, {"api_version", 1}};
        const QJsonObject changes{{"theme", QJsonObject{{"font", QJsonObject{{"size", 16}}}}}};
        auto oversized = manifest;
        oversized["extra"] = QString(65536, 'x');
        auto native = manifest;
        native["kind"] = "cpp";
        manifest["permissions"] = QJsonArray{"catalog.applications.read"};
        exchange(initialize() + call(2, "foradeck_validate_manifest", {{"manifest", oversized}}) +
                 call(3, "foradeck_create_plugin", {{"manifest", native}, {"changes", changes}}) +
                 call(4, "foradeck_create_plugin", {{"manifest", manifest}, {"changes", changes}}) +
                 call(5, "foradeck_validate_ui",
                      {{"changes", QJsonObject{{"layouts", QJsonObject{{"trust", QJsonValue::Null}}}}}}));
        QCOMPARE(replies.size(), 5);
        for (const auto &reply : replies.mid(1)) {
            QVERIFY(result(reply).value("isError").toBool());
            QVERIFY(!result(reply).value("structuredContent").toObject().contains("files"));
        }
    }
};

QTEST_GUILESS_MAIN(McpTest)
#include "mcp_test.moc"
