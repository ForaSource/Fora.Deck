#include <algorithm>
#include <QCoreApplication>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QUrl>

#include "Application.h"
#include "SqliteHelpers.h"
#include "WorkspaceTypes.h"

namespace {
bool valid_text(const QString &text, const qsizetype limit) {
    return text.size() <= limit && std::none_of(text.cbegin(), text.cend(), [](const QChar character) {
               return character.category() == QChar::Other_Control;
           });
}

bool valid_geometry(const QRectF &rect) {
    return rect.isValid() && rect.left() >= 0 && rect.top() >= 0 && rect.right() <= 1.000001 &&
           rect.bottom() <= 1.000001;
}

bool valid_control(const workspace_control &control) {
    return (!control.automation_id.isEmpty() || !control.class_name.isEmpty()) &&
           (!control.parent_id.isEmpty() || !control.parent_class.isEmpty()) && !control.label.trimmed().isEmpty() &&
           valid_text(control.label, 128) && valid_text(control.automation_id, 256) &&
           valid_text(control.class_name, 256) && valid_text(control.parent_id, 256) &&
           valid_text(control.parent_class, 256);
}

QJsonObject control_json(const workspace_control &control) {
    return {{"id", control.automation_id},
            {"class", control.class_name},
            {"parent_id", control.parent_id},
            {"parent_class", control.parent_class},
            {"label", control.label}};
}

workspace_control read_control(const QJsonObject &object) {
    return {object.value("id").toString(), object.value("class").toString(), object.value("parent_id").toString(),
            object.value("parent_class").toString(), object.value("label").toString()};
}
}

bool foradeck::valid_workspace_condition(const workspace_condition &condition) {
    if (condition.timeout_seconds < 1 || condition.timeout_seconds > 600)
        return false;
    if (condition.manual)
        return condition.application_key.isEmpty() && condition.window_class.isEmpty() &&
               condition.window_id.isEmpty() && condition.button == workspace_control{} &&
               condition.status == workspace_control{} && condition.ready_text.isEmpty();
    return condition.application_key.size() == 64 &&
           std::ranges::all_of(condition.application_key,
                               [](const QChar ch) { return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'); }) &&
           !condition.window_class.isEmpty() && valid_text(condition.window_class, 256) &&
           valid_text(condition.window_id, 256) && valid_control(condition.button) && valid_control(condition.status) &&
           !condition.ready_text.trimmed().isEmpty() && valid_text(condition.ready_text, 128) &&
           condition.status.label != condition.ready_text;
}

QJsonObject foradeck::workspace_condition_json(const workspace_condition &condition) {
    QJsonObject result{{"mode", condition.manual ? "manual" : "windows"},
                       {"timeout_seconds", condition.timeout_seconds}};
    if (!condition.manual) {
        result.insert("application_key", condition.application_key);
        result.insert("window_class", condition.window_class);
        result.insert("window_id", condition.window_id);
        result.insert("button", control_json(condition.button));
        result.insert("status", control_json(condition.status));
        result.insert("ready_text", condition.ready_text);
    }
    return result;
}

std::optional<workspace_condition> foradeck::workspace_condition_from_json(const QJsonObject &object) {
    workspace_condition condition;
    condition.manual = object.value("mode").toString() == "manual";
    condition.timeout_seconds = object.value("timeout_seconds").toInt();
    if (!condition.manual) {
        condition.application_key = object.value("application_key").toString();
        condition.window_class = object.value("window_class").toString();
        condition.window_id = object.value("window_id").toString();
        condition.button = read_control(object.value("button").toObject());
        condition.status = read_control(object.value("status").toObject());
        condition.ready_text = object.value("ready_text").toString();
    }
    // Unknown fields, missing selectors and type conversions must never weaken a saved rule.
    if (!valid_workspace_condition(condition) || workspace_condition_json(condition) != object)
        return std::nullopt;
    return condition;
}

QString foradeck::workspace_name_key(const QString &name) {
    return name.trimmed().normalized(QString::NormalizationForm_C).toCaseFolded();
}

bool foradeck::valid_workspace_url(const QString &address) {
    if (!valid_text(address, 4096))
        return false;
    const QUrl url(address, QUrl::StrictMode);
    return url.isValid() && (url.scheme() == "http" || url.scheme() == "https") && !url.host().isEmpty() &&
           url.userInfo().isEmpty();
}

QString foradeck::workspace_browser_set_issue(const workspace_browser_set &set) {
    if (set.urls.isEmpty() || set.urls.size() > workspace_browser_url_limit)
        return QCoreApplication::translate("Workspaces", "Add between 1 and %1 web links.")
            .arg(workspace_browser_url_limit);
    qsizetype encoded_length = 0;
    for (qsizetype index = 0; index < set.urls.size(); ++index) {
        const auto &address = set.urls[index];
        if (!valid_workspace_url(address))
            return QCoreApplication::translate("Workspaces", "Link %1 needs an HTTP or HTTPS URL without credentials.")
                .arg(index + 1);
        encoded_length += QUrl(address, QUrl::StrictMode).toEncoded().size() + 4;
    }
    // Leave room for the browser path, profile options and configured arguments on Windows.
    if (encoded_length > 24000)
        return QCoreApplication::translate("Workspaces", "These links are too long to open together. Split the set.");
    return {};
}

QString foradeck::workspace_item_issue(const workspace_item &item) {
    if (item.condition && (item.kind != workspace_item_kind::application || item.browser_set || item.requires_ready ||
                           !item.reuse_existing || !item.enabled || !valid_workspace_condition(*item.condition)))
        return QCoreApplication::translate("Automation",
                                           "Choose an enabled client with window reuse and a valid readiness check.");
    if (item.id < 0 || !valid_text(item.display_name, 256) || !valid_text(item.target, 4096) ||
        !valid_text(item.launch_profile, 1024) || !Application::valid_launch_profile_id(item.launch_profile))
        return QCoreApplication::translate("Workspaces", "Invalid resource details.");
    if (item.kind == workspace_item_kind::application) {
        if (item.application_id < 0 || !item.target.isEmpty())
            return QCoreApplication::translate("Workspaces", "Choose an application from the library.");
    } else if (item.application_id || item.placement || !item.launch_profile.isEmpty()) {
        return QCoreApplication::translate("Workspaces", "Application options require a library application.");
    }
    if (item.placement && (!valid_text(item.placement->monitor_id, 256) || !valid_geometry(item.placement->geometry)))
        return QCoreApplication::translate("Workspaces", "Invalid window placement.");
    if (item.browser_set) {
        if (item.kind != workspace_item_kind::application || item.reuse_existing ||
            (!item.launch_profile.isEmpty() && !item.launch_profile.startsWith("profile:")))
            return QCoreApplication::translate("Workspaces", "Invalid browser set options.");
        return workspace_browser_set_issue(*item.browser_set);
    }

    switch (item.kind) {
    case workspace_item_kind::application:
        return {};
    case workspace_item_kind::file:
    case workspace_item_kind::folder:
        if (!QDir::isAbsolutePath(item.target) || item.target.startsWith(':'))
            return QCoreApplication::translate("Workspaces", "Enter an absolute file or folder path.");
        return {};
    case workspace_item_kind::url:
        if (!valid_workspace_url(item.target))
            return QCoreApplication::translate("Workspaces", "Enter an HTTP or HTTPS URL without credentials.");
        return {};
    }
    return QCoreApplication::translate("Workspaces", "Unknown resource type.");
}

QString foradeck::workspace_record_issue(const workspace_record &record) {
    if (record.id < 0 || record.name.trimmed().isEmpty() || !valid_text(record.name, 128))
        return QCoreApplication::translate("Workspaces", "Enter a workspace name of up to 128 characters.");
    if (record.items.isEmpty() || record.items.size() > workspace_item_limit)
        return QCoreApplication::translate("Workspaces", "Add between 1 and %1 resources.").arg(workspace_item_limit);
    QSet<qint64> ids;
    bool has_condition = false;
    for (const auto &item : record.items) {
        // A single, earlier client makes dependencies acyclic even while editing unsaved items.
        if (item.requires_ready && !has_condition)
            return QCoreApplication::translate("Automation", "Move the client before every dependent resource.");
        if (item.condition && has_condition)
            return QCoreApplication::translate("Automation", "A workspace can have one readiness check.");
        has_condition |= item.condition.has_value();
        if (item.id && ids.contains(item.id))
            return QCoreApplication::translate("Workspaces", "A resource ID occurs more than once.");
        if (item.id)
            ids.insert(item.id);
        if (const auto issue = workspace_item_issue(item); !issue.isEmpty())
            return issue;
    }
    return {};
}

QVector<workspace_record> foradeck::read_workspaces(sqlite3 *const connection, const bool browser_sets,
                                                    const bool conditions) {
    QVector<workspace_record> records;
    std::optional<SqliteStatement> rules;
    if (conditions)
        rules.emplace(connection, "SELECT rule FROM workspace_condition WHERE item_id=?;");
    if (browser_sets) {
        SqliteStatement columns(connection, "SELECT item_id,private_window,urls FROM workspace_browser_set LIMIT 0;");
        columns.next();
    }
    SqliteStatement rows(connection, "SELECT id,name,name_key,created_at,updated_at FROM workspace ORDER BY name_key;");
    SqliteStatement columns(connection, R"(
        SELECT i.id,i.position,i.kind,i.application_id,i.target,i.display_name,i.launch_profile,i.enabled,i.reuse_existing,
               w.item_id,w.monitor_id,w.x,w.y,w.width,w.height,w.maximized
        FROM workspace_item i LEFT JOIN workspace_window w ON w.item_id=i.id LIMIT 0;
    )");
    columns.next();
    while (rows.next()) {
        workspace_record record{rows.number(0), rows.qtext(1), {}};
        SqliteStatement items(connection, R"(
            SELECT i.id,i.position,i.kind,i.application_id,i.target,i.display_name,i.launch_profile,i.enabled,i.reuse_existing,
                   w.item_id,w.monitor_id,w.x,w.y,w.width,w.height,w.maximized
            FROM workspace_item i LEFT JOIN workspace_window w ON w.item_id=i.id
            WHERE i.workspace_id=? ORDER BY i.position;
        )");
        items.bind(1, record.id);
        while (items.next()) {
            if (items.number(0) <= 0 || items.number(1) != record.items.size() ||
                record.items.size() >= workspace_item_limit || items.number(2) < 0 || items.number(2) > 3 ||
                (items.number(7) != 0 && items.number(7) != 1) || (items.number(8) != 0 && items.number(8) != 1) ||
                (items.number(15) != 0 && items.number(15) != 1))
                throw std::runtime_error(
                    QCoreApplication::translate("Workspaces", "Profile contains an invalid workspace item")
                        .toStdString());
            workspace_item item{items.number(0),
                                static_cast<workspace_item_kind>(items.number(2)),
                                items.number(3),
                                items.qtext(4),
                                items.qtext(5),
                                items.qtext(6),
                                items.number(7) != 0,
                                items.number(8) != 0,
                                {}};
            if (items.number(9))
                item.placement = workspace_placement{items.qtext(10),
                                                     {items.real(11), items.real(12), items.real(13), items.real(14)},
                                                     items.number(15) != 0};
            if (browser_sets) {
                SqliteStatement browser(connection,
                                        "SELECT private_window,urls FROM workspace_browser_set WHERE item_id=?;");
                browser.bind(1, item.id);
                if (browser.next()) {
                    const auto private_window = browser.number(0);
                    const auto urls = QJsonDocument::fromJson(browser.qtext(1).toUtf8());
                    if ((private_window != 0 && private_window != 1) || !urls.isArray())
                        throw std::runtime_error("Profile contains an invalid browser set");
                    item.browser_set = workspace_browser_set{private_window != 0, {}};
                    for (const auto &url : urls.array())
                        item.browser_set->urls.append(url.toString());
                }
            }
            if (rules) {
                rules->bind(1, item.id);
                if (rules->next()) {
                    const auto rule = rules->qtext(0);
                    if (rule == "requires_ready") {
                        item.requires_ready = true;
                    } else {
                        if (rule.size() <= 32768)
                            item.condition =
                                workspace_condition_from_json(QJsonDocument::fromJson(rule.toUtf8()).object());
                        if (!item.condition)
                            throw std::runtime_error("Profile contains an invalid workspace condition");
                    }
                    if (rules->next())
                        throw std::runtime_error("Profile contains duplicate workspace conditions");
                }
                rules->reset();
            }
            record.items.append(std::move(item));
        }
        if (record.id <= 0 || rows.qtext(2) != workspace_name_key(record.name) ||
            !workspace_record_issue(record).isEmpty())
            throw std::runtime_error(
                QCoreApplication::translate("Workspaces", "Profile contains an invalid workspace").toStdString());
        records.append(std::move(record));
    }
    return records;
}
