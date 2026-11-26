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
        if (item.kind != workspace_item_kind::application || item.placement || item.reuse_existing ||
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
    for (const auto &item : record.items) {
        if (item.id && ids.contains(item.id))
            return QCoreApplication::translate("Workspaces", "A resource ID occurs more than once.");
        if (item.id)
            ids.insert(item.id);
        if (const auto issue = workspace_item_issue(item); !issue.isEmpty())
            return issue;
    }
    return {};
}

QVector<workspace_record> foradeck::read_workspaces(sqlite3 *const connection, const bool browser_sets) {
    QVector<workspace_record> records;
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
