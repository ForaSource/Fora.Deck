#pragma once

#include <QIcon>
#ifdef FORADECK_ENABLE_BROWSER_EXTENSION
#include <functional>
#include <QLocalServer>
#include <QLockFile>
#include <QSet>
#endif
#include <QNetworkAccessManager>
#include <QPersistentModelIndex>
#include <QStringList>
#include <QStringView>
#include <QUrl>
#include <QVector>

#include "browser_session.h"

class QTreeWidget;
class QTreeWidgetItem;
class QWidget;
struct app_record;
struct ui_context;

class BrowserTabIcons {
public:
    explicit BrowserTabIcons(QTreeWidget &tree);
    void set(QTreeWidgetItem &item, const browser_capture_link &link);

private:
    struct entry {
        QIcon icon;
        QList<QPersistentModelIndex> waiting;
    };
    QTreeWidget &tree;
    QIcon web_icon;
    QHash<QUrl, entry> entries;
    QNetworkAccessManager network;
};

#ifdef FORADECK_ENABLE_BROWSER_EXTENSION
class QLocalSocket;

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

QString setup_browser_extension(const app_record &browser);
bool browser_extension_supported(QStringView family);
#endif

QVector<browser_capture_window> import_live_browser_windows(const ui_context &context, QWidget *parent,
                                                            const app_record &browser);
QStringList import_browser_links(const ui_context &context, QWidget *parent, app_record browser, qsizetype limit,
                                 QString profile = {});
