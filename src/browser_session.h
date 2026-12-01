#pragma once

#include <QByteArray>
#include <QString>
#include <QUrl>
#include <QVector>
#include <stop_token>

struct app_record;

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

namespace foradeck {
bool newer_browser_window(const browser_capture_window &left, const browser_capture_window &right);
QUrl browser_favicon_url(const QString &source, const QString &page);
void load_browser_favicons(const QString &profile_directory, const QString &family,
                           QVector<browser_capture_window> &windows);
QVector<browser_capture_window> read_browser_session(const QString &profile_directory, const QString &family);
QVector<browser_capture_window> saved_browser_windows(const app_record &browser, const QString &profile = {});
QString browser_devtools_file(const app_record &browser);
QVector<browser_capture_window> read_browser_devtools(const QString &connection_file, const QString &family,
                                                      std::stop_token stop = {});
}
