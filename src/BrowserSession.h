#pragma once

#include <functional>
#include <optional>
#include <QByteArray>
#include <QSet>
#include <QString>
#include <QUrl>
#include <QUuid>
#include <QVector>
#include <stop_token>
#include <utility>
#include <variant>

struct app_record;
class QJsonArray;

struct browser_capture_link {
    QString title;
    QString url;
    QUrl favicon;
    QByteArray favicon_data{};
};

enum class browser_capture_source { extension, saved_session, devtools };

struct browser_capture_window {
    QString family;
    QString title;
    QString active_title;
    QVector<browser_capture_link> links;
    bool truncated = false;
    QString profile_id{};
    browser_capture_source source = browser_capture_source::extension;
    qint64 last_active_ms = 0;
    qint64 saved_at_ms = 0;
    bool was_active = false;
    qint64 window_id = -1; // Source-local; this is not an operating system window handle.
};

// Short-lived launch evidence. Never persist URLs, history entries or window titles here.
struct firefox_tab_check {
    QString recovery;
    qint64 session_start = 0;
    qint64 updated = 0;
    QVector<QSet<QUuid>> windows;
    bool operator==(const firefox_tab_check &) const = default;
};

struct chromium_tab_check {
    QString directory;
    QString family;
    QString session_name;
    qint64 modified = 0;
    QSet<qint32> windows;
    QSet<qint32> tabs;
    bool cold = false;
    bool operator==(const chromium_tab_check &) const = default;
};

struct browser_tab_request {
    QStringList urls;
    qint64 launched;
};

using browser_tab_check = std::variant<firefox_tab_check, chromium_tab_check>;

namespace browser_session_detail {
struct devtools_snapshot {
    QVector<browser_capture_window> windows;
    QVector<QStringList> target_ids;
};

devtools_snapshot devtools_windows(const QJsonArray &targets, const QJsonArray &discovery, const QString &context,
                                   const QString &family, const std::function<int(const QString &)> &window_for_target,
                                   std::stop_token stop = {});
}

namespace foradeck {
QString workspace_browser_profile(const app_record &browser, const QString &profile);
std::optional<browser_tab_check> begin_browser_tab_check(const QString &directory, const QString &family, bool cold);
QString browser_tab_check_file(const browser_tab_check &before);
// Empty means the source or correspondence is unreliable. Counts include repeated URLs.
QVector<qsizetype> browser_tab_counts(const browser_tab_check &before, const QString &path,
                                      const QVector<browser_tab_request> &requests);
bool browser_tabs_found(const browser_tab_check &before, const QString &path,
                        const QVector<browser_tab_request> &requests);
QString firefox_workspace_profile(const app_record &browser, const QString &profile);
std::optional<firefox_tab_check> begin_firefox_tab_check(const QString &directory);
bool firefox_tabs_found(const firefox_tab_check &before, const QStringList &urls, qint64 launched);
bool newer_browser_window(const browser_capture_window &left, const browser_capture_window &right);
QUrl browser_favicon_url(const QString &source, const QString &page);
// The optional DevTools fallback shares the remaining inline image budget with the profile cache.
qsizetype load_browser_favicons(const QString &profile_directory, const QString &family,
                                QVector<browser_capture_window> &windows, std::stop_token stop = {});
QVector<browser_capture_window> read_browser_session(const QString &profile_directory, const QString &family);
QVector<browser_capture_window> read_browser_profiles(const QVector<std::pair<QString, QString>> &directories,
                                                      const QString &family, std::stop_token stop, bool latest_only);
QVector<browser_capture_window> saved_browser_windows(const app_record &browser, const QString &profile = {},
                                                      std::stop_token stop = {}, bool latest_only = false);
QString browser_devtools_file(const app_record &browser);
QVector<browser_capture_window> read_browser_devtools(const QString &connection_file, const QString &family,
                                                      std::stop_token stop = {});
}
