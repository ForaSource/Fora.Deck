#include <algorithm>
#include <QCoreApplication>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPlainTextEdit>

#include "ai_review.h"
#include "UiHelpers.h"

QString ai_review::escape_format_controls(const QString &text) {
    QString display;
    display.reserve(text.size());
    for (const auto c : text) {
        if (c.category() == QChar::Other_Format || c.category() == QChar::Separator_Line ||
            c.category() == QChar::Separator_Paragraph)
            display.append(QString("\\u%1").arg(static_cast<unsigned>(c.unicode()), 4, 16, QLatin1Char('0')));
        else
            display.append(c);
    }
    return display;
}

namespace {
QString details_text(QJsonObject data) {
    // Keep the entire proposed change. Only bound the related records shown in this view.
    const auto links = data.value("linkedRecords").toArray();
    if (!links.isEmpty()) {
        qsizetype remaining = 512 * 1024;
        QJsonArray visible;
        for (const auto &link : links) {
            remaining -= QJsonDocument(link.toObject()).toJson(QJsonDocument::Indented).size();
            if (remaining < 0)
                break;
            visible.append(link);
        }
        if (visible.size() < links.size()) {
            data.insert("linkedRecords", visible);
            data.insert("omittedLinkedRecords", links.size() - visible.size());
        }
    }
    return ai_review::escape_format_controls(QString::fromUtf8(QJsonDocument(data).toJson(QJsonDocument::Indented)));
}

QString field_name(const QString &key) {
    const QHash<QString, QString> names{
        {"name", QCoreApplication::translate("AiReview", "Name")},
        {"tags", QCoreApplication::translate("AiReview", "Tags")},
        {"aliases", QCoreApplication::translate("AiReview", "Other names")},
        {"favorite", QCoreApplication::translate("AiReview", "Favorite")},
        {"path", QCoreApplication::translate("AiReview", "File")},
        {"target", QCoreApplication::translate("AiReview", "Location")},
        {"workingDirectory", QCoreApplication::translate("AiReview", "Working folder")},
        {"arguments", QCoreApplication::translate("AiReview", "Launch options")},
        {"defaultLaunchProfile", QCoreApplication::translate("AiReview", "Launch profile")},
        {"profile", QCoreApplication::translate("AiReview", "Profile")},
        {"sequence", QCoreApplication::translate("AiReview", "Shortcut")},
        {"query", QCoreApplication::translate("AiReview", "Search")},
        {"tag", QCoreApplication::translate("AiReview", "Tag")},
        {"enabled", QCoreApplication::translate("AiReview", "Enabled")},
        {"theme", QCoreApplication::translate("AiReview", "Theme")},
        {"overlayRows", QCoreApplication::translate("AiReview", "Rows in quick search")},
        {"relaunch", QCoreApplication::translate("AiReview", "When opening again")},
        {"cpu", QCoreApplication::translate("AiReview", "Show CPU usage")},
        {"memory", QCoreApplication::translate("AiReview", "Show memory usage")},
        {"historyMinutes", QCoreApplication::translate("AiReview", "Keep history for this many minutes")},
        {"pluginTheme", QCoreApplication::translate("AiReview", "Plugin theme")},
        {"library", QCoreApplication::translate("AiReview", "Library")},
        {"favorites", QCoreApplication::translate("AiReview", "Favorites")},
        {"running", QCoreApplication::translate("AiReview", "Running applications")},
        {"workspaces", QCoreApplication::translate("AiReview", "Workspaces")},
        {"scenarios", QCoreApplication::translate("AiReview", "Workspaces")},
        {"my_files", QCoreApplication::translate("AiReview", "My files")},
        {"plugins", QCoreApplication::translate("AiReview", "Plugins")},
        {"settings", QCoreApplication::translate("AiReview", "Settings")},
        {"system_monitor", QCoreApplication::translate("AiReview", "System activity")},
        {"tutorial", QCoreApplication::translate("AiReview", "Quick tour")},
        {"welcome", QCoreApplication::translate("AiReview", "Welcome")},
        {"library_health", QCoreApplication::translate("AiReview", "Library health")},
        {"update_settings", QCoreApplication::translate("AiReview", "Updates")},
        {"focus_search", QCoreApplication::translate("AiReview", "Search")},
        {"light", QCoreApplication::translate("AiReview", "Light")},
        {"dark", QCoreApplication::translate("AiReview", "Dark")},
        {"system", QCoreApplication::translate("AiReview", "System theme")},
        {"activate", QCoreApplication::translate("AiReview", "Switch to the open window")},
        {"new", QCoreApplication::translate("AiReview", "Open a new window")}};
    return names.value(key);
}

QString safe_text(QString text) {
    for (auto &character : text)
        if (character.category() == QChar::Other_Format || character.isSpace())
            character = ' ';
    return text.trimmed();
}

QString visible_value(const QString &key, const QJsonValue &value) {
    if (value.isBool())
        return value.toBool() ? QCoreApplication::translate("AiReview", "Yes")
                              : QCoreApplication::translate("AiReview", "No");
    if (value.isDouble())
        return QString::number(value.toInteger());
    if (value.isArray()) {
        QStringList names;
        for (const auto &part : value.toArray())
            if (part.isString())
                names << safe_text(part.toString());
        return names.join(", ");
    }
    const auto text = safe_text(value.toString());
    if (key == "theme" || key == "section" || key == "relaunch")
        return field_name(text);
    return text;
}

QString display_change(const QString &key, const QJsonValue &before, const QJsonValue &after) {
    auto title = field_name(key);
    if (title.isEmpty() || before == after)
        return {};
    const auto previous = visible_value(key, before);
    const auto next = visible_value(key, after);
    if (next.isEmpty() && previous.isEmpty())
        return {};
    const auto old = previous.isEmpty() ? QString{} : previous + "  →  ";
    return title + "    " + old + (next.isEmpty() ? QCoreApplication::translate("AiReview", "Remove") : next);
}

QStringList resource_names(const QJsonArray &resources, const QHash<QString, QString> &names = {}) {
    QStringList rows;
    const auto title_for = [&names](const QJsonObject &item) {
        auto title = item.value("target").toString();
        if (title.isEmpty())
            title = item.value("name").toString(item.value("displayName").toString());
        if (title.isEmpty())
            title = names.value(item.value("applicationId").toString());
        return safe_text(title);
    };
    QHash<QString, qsizetype> counts;
    for (const auto &resource : resources)
        ++counts[title_for(resource.toObject())];
    for (const auto &resource : resources) {
        const auto item = resource.toObject();
        auto line = title_for(item);
        auto pages = item.value("browserSet").toObject().value("urls").toArray();
        if (item.contains("urls"))
            pages = item.value("urls").toArray();
        const auto id = item.value("applicationId").toString(item.value("id").toString());
        if (line.isEmpty() && !id.isEmpty() && !item.contains("urls"))
            line = "#" + id;
        else if (!line.isEmpty() && !id.isEmpty() && counts.value(line) > 1)
            line += " · #" + id;
        if (!line.isEmpty()) {
            if (item.contains("privateWindow") && item.contains("profile")) {
                const auto profile = safe_text(item.value("profile").toString());
                line += " · " + QCoreApplication::translate("BrowserSet", "Launch profile") + " · " +
                        (profile.isEmpty() ? QCoreApplication::translate("BrowserSet", "Browser default") : profile);
                line += " · " + (item.value("privateWindow").toBool()
                                     ? QCoreApplication::translate("BrowserSet", "Private window")
                                     : QCoreApplication::translate("BrowserSet", "Normal window"));
            }
            if (!item.value("enabled").toBool(true))
                line += " · " + QCoreApplication::translate("AiReview", "Off");
            if (item.contains("condition"))
                line += " · " + QCoreApplication::translate("AiReview", "Wait for a connection");
            if (item.value("requiresReady").toBool() || item.value("afterReadiness").toBool())
                line += " · " + QCoreApplication::translate("AiReview", "After connection");
            rows << line;
        }
        for (const auto &page : pages)
            rows << safe_text(page.toString());
    }
    return rows;
}
}

QString ai_review::action(const QString &tool_name) {
    const QHash<QString, QString> actions{
        {"assign_tags", QCoreApplication::translate("AiReview", "Assign tags")},
        {"undo_removal", QCoreApplication::translate("AiReview", "Restore removed applications")},
        {"launch", QCoreApplication::translate("AiReview", "Launch an application")},
        {"list_launch_profiles", QCoreApplication::translate("AiReview", "View launch options")},
        {"get_shortcut", QCoreApplication::translate("AiReview", "View a shortcut")},
        {"set_shortcut", QCoreApplication::translate("AiReview", "Change a shortcut")},
        {"open_folder", QCoreApplication::translate("AiReview", "Open an application folder")},
        {"refresh_availability", QCoreApplication::translate("AiReview", "Check installed applications")},
        {"discover", QCoreApplication::translate("AiReview", "Find installed applications")},
        {"discovery_status", QCoreApplication::translate("AiReview", "View scan progress")},
        {"cancel_discovery", QCoreApplication::translate("AiReview", "Stop the scan")},
        {"check_workspace", QCoreApplication::translate("AiReview", "Check a workspace")},
        {"run_workspace", QCoreApplication::translate("AiReview", "Run a workspace")},
        {"recheck_tabs", QCoreApplication::translate("AiReview", "Check tabs again")},
        {"cancel_workspace", QCoreApplication::translate("AiReview", "Stop a workspace run")},
        {"get_run_report", QCoreApplication::translate("AiReview", "View a run report")},
        {"list_run_reports", QCoreApplication::translate("AiReview", "View recent runs")},
        {"run_scenario", QCoreApplication::translate("AiReview", "Run a scenario")},
        {"cancel_scenario", QCoreApplication::translate("AiReview", "Stop a scenario")},
        {"scenario_status", QCoreApplication::translate("AiReview", "Check scenario progress")},
        {"login_workspace", QCoreApplication::translate("AiReview", "Change what runs at sign-in")},
        {"get_system_usage", QCoreApplication::translate("AiReview", "View system activity")},
        {"get_running_apps", QCoreApplication::translate("AiReview", "View running applications")},
        {"get_usage_history", QCoreApplication::translate("AiReview", "View recent system activity")},
        {"activate_window", QCoreApplication::translate("AiReview", "Switch to a window")},
        {"close_window", QCoreApplication::translate("AiReview", "Close a window")},
        {"terminate_window", QCoreApplication::translate("AiReview", "Force quit an application")},
        {"list_files", QCoreApplication::translate("AiReview", "View saved files")},
        {"save_file", QCoreApplication::translate("AiReview", "Add to My files")},
        {"edit_file", QCoreApplication::translate("AiReview", "Change saved file details")},
        {"remove_file", QCoreApplication::translate("AiReview", "Remove from My files")},
        {"open_file", QCoreApplication::translate("AiReview", "Open a file")},
        {"open_url", QCoreApplication::translate("AiReview", "Open a web page")},
        {"apply_filter", QCoreApplication::translate("AiReview", "Apply a filter")},
        {"get_settings", QCoreApplication::translate("AiReview", "View settings")},
        {"set_settings", QCoreApplication::translate("AiReview", "Change settings")},
        {"list_plugins", QCoreApplication::translate("AiReview", "View installed plugins")},
        {"list_market", QCoreApplication::translate("AiReview", "Browse available plugins")},
        {"refresh_market", QCoreApplication::translate("AiReview", "Refresh available plugins")},
        {"install_plugin", QCoreApplication::translate("AiReview", "Install a plugin")},
        {"uninstall_plugin", QCoreApplication::translate("AiReview", "Uninstall a plugin")},
        {"set_plugin", QCoreApplication::translate("AiReview", "Change a plugin")},
        {"show", QCoreApplication::translate("AiReview", "Open a section")},
        {"add_app", QCoreApplication::translate("AiReview", "Add an application")},
        {"edit_app", QCoreApplication::translate("AiReview", "Edit an application")},
        {"remove_app", QCoreApplication::translate("AiReview", "Remove an application from the library")},
        {"add_tag", QCoreApplication::translate("AiReview", "Create a tag")},
        {"edit_tag", QCoreApplication::translate("AiReview", "Rename a tag")},
        {"remove_tag", QCoreApplication::translate("AiReview", "Remove a tag")},
        {"add_filter", QCoreApplication::translate("AiReview", "Create a filter")},
        {"edit_filter", QCoreApplication::translate("AiReview", "Edit a filter")},
        {"remove_filter", QCoreApplication::translate("AiReview", "Delete a filter")},
        {"add_scenario", QCoreApplication::translate("AiReview", "Create a scenario")},
        {"edit_scenario", QCoreApplication::translate("AiReview", "Edit a scenario")},
        {"remove_scenario", QCoreApplication::translate("AiReview", "Delete a scenario")},
        {"add_workspace", QCoreApplication::translate("AiReview", "Create a workspace")},
        {"edit_workspace", QCoreApplication::translate("AiReview", "Edit a workspace")},
        {"remove_workspace", QCoreApplication::translate("AiReview", "Delete a workspace")}};
    const auto key = tool_name.startsWith("foradeck_") ? tool_name.mid(9) : tool_name;
    if (actions.contains(key))
        return actions.value(key);
    if (key.endsWith("apps") || key == "get_app")
        return QCoreApplication::translate("AiReview", "View applications");
    if (key.contains("workspace"))
        return QCoreApplication::translate("AiReview", "View workspaces");
    if (key.contains("scenario"))
        return QCoreApplication::translate("AiReview", "View scenarios");
    if (key.contains("tag"))
        return QCoreApplication::translate("AiReview", "View tags");
    if (key.contains("filter"))
        return QCoreApplication::translate("AiReview", "View filters");
    return QCoreApplication::translate("AiReview", "Review changes");
}

QString ai_review::outcome(const QString &state) {
    const QHash<QString, QString> statuses{
        {"applied", QCoreApplication::translate("AiReview", "Changes saved")},
        {"accepted", QCoreApplication::translate("AiReview", "Request accepted")},
        {"pending", QCoreApplication::translate("AiReview", "Waiting for confirmation")},
        {"cancelled", QCoreApplication::translate("AiReview", "Cancelled")},
        {"timeout", QCoreApplication::translate("AiReview", "Timed out")},
        {"unconfirmed", QCoreApplication::translate("AiReview", "Check the result before trying again")},
        {"revoked", QCoreApplication::translate("AiReview", "Access withdrawn")},
        {"permission_denied", QCoreApplication::translate("AiReview", "Permission required")},
        {"invalid_input", QCoreApplication::translate("AiReview", "Check the supplied details")},
        {"stale_target", QCoreApplication::translate("AiReview", "The selection changed")},
        {"busy", QCoreApplication::translate("AiReview", "Wait for the current action to finish")},
        {"read", QCoreApplication::translate("AiReview", "Viewed")},
        {"preflight", QCoreApplication::translate("AiReview", "Checking before launch")},
        {"unchanged", QCoreApplication::translate("AiReview", "Already up to date")},
        {"already_saved", QCoreApplication::translate("AiReview", "Already saved")},
        {"shown", QCoreApplication::translate("AiReview", "Opened")},
        {"scanning", QCoreApplication::translate("AiReview", "Searching")},
        {"checking", QCoreApplication::translate("AiReview", "Checking")},
        {"refreshing", QCoreApplication::translate("AiReview", "Refreshing")},
        {"cancellation_requested", QCoreApplication::translate("AiReview", "Stopping")},
        {"restart_required", QCoreApplication::translate("AiReview", "Restart Fora.Deck to finish")},
        {"preference_saved", QCoreApplication::translate("AiReview", "Settings saved")},
        {"installed_disabled", QCoreApplication::translate("AiReview", "Installed and turned off")},
        {"removed", QCoreApplication::translate("AiReview", "Removed")},
        {"denied", QCoreApplication::translate("AiReview", "Access denied")},
        {"stale", QCoreApplication::translate("AiReview", "Window changed")},
        {"unavailable", QCoreApplication::translate("AiReview", "Unavailable")}};
    return statuses.value(state, QCoreApplication::translate("AiReview", "Could not complete the action"));
}

QString ai_review::summary(const QJsonObject &details) {
    QStringList rows;
    for (const auto *key : {"application", "app", "name", "title", "scenario", "workspace", "filter", "url", "effect",
                            "source", "section"}) {
        const auto line = visible_value(key, details.value(key));
        if (!line.isEmpty())
            rows << line;
    }
    if (details.contains("addTags"))
        rows << QCoreApplication::translate("AiReview", "Add tags %1")
                    .arg(visible_value("tags", details.value("addTags")));
    QStringList resources;
    for (const auto *key : {"applications", "targets", "externalResources"})
        resources << resource_names(details.value(key).toArray());
    if (resources.size() > 1)
        rows << QCoreApplication::translate("AiReview", "Targets: %1").arg(resources.size());
    rows << resources;
    if (details.contains("newInstance") && details.value("newInstance").toBool())
        rows << QCoreApplication::translate("AiReview", "Open a new window");
    if (details.contains("arguments")) {
        const auto options = visible_value("arguments", details.value("arguments"));
        rows << (options.isEmpty() ? QCoreApplication::translate("AiReview", "Ignore saved launch options this time")
                                   : QCoreApplication::translate("AiReview", "Use once — %1").arg(options));
    }
    for (const auto *key : {"path", "sequence", "query", "enabled", "favorite", "tags", "profile"}) {
        const auto line = display_change(
            key, key == QStringLiteral("sequence") ? details.value("previous") : QJsonValue{}, details.value(key));
        if (!line.isEmpty())
            rows << line;
    }
    const auto patch = details.value("patch").toObject();
    for (auto it = patch.begin(); it != patch.end(); ++it) {
        const auto line = display_change(it.key(), details.value("before").toObject().value(it.key()), it.value());
        if (!line.isEmpty())
            rows << line;
    }
    return rows.join('\n');
}

QString ai_review::catalog_summary(const QJsonObject &preview) {
    const auto before = preview.value("before").toObject();
    const auto after = preview.value("after").toObject();
    const auto collection = preview.value("collection").toString();
    const auto noun = collection == "catalog.applications"   ? "app"
                      : collection == "catalog.tags"         ? "tag"
                      : collection == "catalog.savedFilters" ? "filter"
                      : collection == "workspaces"           ? "workspace"
                                                             : "scenario";
    const auto operation = before.isEmpty() ? QString("add_") : after.isEmpty() ? QString("remove_") : QString("edit_");
    QStringList rows{action(operation + noun) + " · " +
                     safe_text((before.isEmpty() ? after : before).value("name").toString())};
    if (after.isEmpty() && before.contains("smartFolder")) {
        const auto rule = before.value("smartFolder").toObject();
        rows << QCoreApplication::translate("AiReview",
                                            "Remove the smart folder rule and %1 exclusions. Files will be kept.")
                    .arg(rule.value("excludedCount").toInteger());
        if (rule.value("paused").toBool())
            rows << QCoreApplication::translate("AiReview", "Paused");
    }
    const auto links = preview.value("linkedRecords").toArray();
    QStringList affected;
    QHash<QString, QString> names;
    for (const auto &link : links) {
        const auto item = link.toObject();
        if (item.contains("linkedApplication")) {
            const auto app = item.value("linkedApplication").toObject();
            names.insert(app.value("id").toString(), app.value("name").toString());
        } else if (item.contains("shortcut")) {
            affected << safe_text(item.value("shortcut").toString());
        } else {
            affected << safe_text(
                item.value("name").toString(item.value("before").toObject().value("name").toString()));
        }
    }
    if (!after.isEmpty()) {
        for (const auto *key : {"name", "path", "workingDirectory", "arguments", "defaultLaunchProfile", "tags",
                                "aliases", "favorite", "query", "tag"}) {
            if (before.isEmpty() &&
                (QLatin1String(key) == "name" || (QLatin1String(key) == "favorite" && !after.value(key).toBool())))
                continue;
            const auto row = display_change(key, before.value(key), after.value(key));
            if (!row.isEmpty())
                rows << row;
        }
        for (const auto *key : {"items", "steps"}) {
            const auto proposed = after.value(key).toArray();
            if (proposed == before.value(key).toArray())
                continue;
            rows << QCoreApplication::translate("AiReview", "New order");
            rows << resource_names(proposed, names);
            if (!before.isEmpty() && std::ranges::any_of(before.value(key).toArray(), [](const auto &item) {
                    return item.toObject().contains("condition") || item.toObject().value("requiresReady").toBool();
                }))
                rows << QCoreApplication::translate("AiReview",
                                                    "Check which steps will wait for a connection before you save.");
        }
    }
    affected.removeAll({});
    if (!affected.isEmpty())
        rows << QCoreApplication::translate("AiReview", "Also affects %1").arg(affected.join(", "));
    return rows.join('\n');
}

void ai_review::add_summary(QVBoxLayout *layout, const QString &summary, const QJsonObject &details,
                            const QString &details_title) {
    if (!summary.isEmpty()) {
        auto *summary_label = ui_helpers::label(summary);
        summary_label->setAlignment(Qt::AlignLeft | Qt::AlignTop);
        summary_label->setObjectName("action_summary");
        summary_label->setTextInteractionFlags(Qt::TextSelectableByMouse | Qt::TextSelectableByKeyboard);
        auto *area = ui_helpers::scroll(summary_label);
        area->setFrameShape(QFrame::NoFrame);
        area->setMinimumHeight(72);
        layout->addWidget(area, 1);
    }
    if (details.isEmpty())
        return;
    auto *toggle = ui_helpers::button(QCoreApplication::translate("AiReview", "Details"), "quiet");
    toggle->setCheckable(true);
    toggle->setObjectName("review_details_toggle");
    layout->addWidget(toggle, 0, Qt::AlignLeft);
    auto *technical = new QPlainTextEdit;
    technical->setObjectName("review_details");
    technical->setReadOnly(true);
    technical->setTabChangesFocus(true);
    technical->setAccessibleName(details_title);
    technical->hide();
    layout->addWidget(technical, 1);
    QObject::connect(toggle, &QPushButton::toggled, technical, [technical, details](bool visible) {
        if (visible && technical->document()->isEmpty())
            technical->setPlainText(details_text(details));
        technical->setVisible(visible);
    });
}
