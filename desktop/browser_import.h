#pragma once

#include <functional>
#include <QLocalServer>
#include <QLockFile>
#include <QSet>
#include <QStringList>
#include <QUrl>
#include <QVector>

class QLocalSocket;
class QWidget;
struct ui_context;

struct browser_capture_link {
    QString title;
    QString url;
    QUrl favicon;
};

struct browser_capture_window {
    QString family;
    QString title;
    QString active_title;
    QVector<browser_capture_link> links;
    bool truncated = false;
};

class BrowserCaptureSession final : public QObject {
public:
    using received = std::function<void(const QString &, QVector<browser_capture_window>, bool)>;

    BrowserCaptureSession(QSet<QString> families, received handler);
    bool listening() const { return server.isListening(); }

private:
    QSet<QString> families;
    received handler;
    QLockFile lock;
    QLocalServer server;
    void accept_clients();
    void read_client(QLocalSocket &socket);
};

QString setup_browser_extension(const QString &family);

QStringList import_browser_links(const ui_context &context, QWidget *parent, const QString &family,
                                 const QString &browser_name, qsizetype limit);
