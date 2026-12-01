#include <algorithm>
#include <exception>
#include <QApplication>
#include <QBuffer>
#include <QClipboard>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QHeaderView>
#include <QImageReader>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QLocalServer>
#include <QLocalSocket>
#include <QNetworkReply>
#include <QPainter>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QSettings>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QtConcurrentRun>
#include <QTimer>
#include <QTreeWidget>
#include <QXmlStreamReader>

#include "appearance.h"
#include "ApplicationPaths.h"
#include "browser_import.h"
#include "browser_import_protocol.h"
#include "PlatformIntegration.h"
#include "UiHelpers.h"
#include "WorkspaceTypes.h"

namespace {
#ifdef FORADECK_ENABLE_BROWSER_EXTENSION
QString extension_directory() {
    const QDir binary_directory(QCoreApplication::applicationDirPath());
    const auto near_binary = binary_directory.absoluteFilePath("browser-extension");
    if (QFileInfo::exists(near_binary + "/manifest.json"))
        return near_binary;
    return QDir::cleanPath(binary_directory.absoluteFilePath(FORADECK_EXTENSION_INSTALL_PATH));
}

bool register_host(const QString &family) {
    const auto executable = QCoreApplication::applicationDirPath() + "/foradeck-browser-host"
#ifdef Q_OS_WIN
                            + ".exe"
#endif
        ;
    if (!QFileInfo(executable).isExecutable() || !QFileInfo::exists(extension_directory() + "/manifest.json"))
        return false;
    const bool firefox = family == "firefox";
#ifdef Q_OS_WIN
    const auto directory = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) +
                           "/Fora.Deck/browser-integration/" + family;
#else
    const auto config = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    const auto directory = firefox            ? QDir::homePath() + "/.mozilla/native-messaging-hosts"
                           : family == "edge" ? config + "/microsoft-edge/NativeMessagingHosts"
                                              : config + "/google-chrome/NativeMessagingHosts";
#endif
    if (directory.isEmpty() || !QDir().mkpath(directory))
        return false;
    const auto manifest_path = directory + '/' + browser_import::host_name + ".json";
    QSaveFile file(manifest_path);
    const QJsonObject manifest{{"name", browser_import::host_name},
                               {"description", "Fora.Deck workspace link import"},
                               {"type", "stdio"},
                               {"path", QDir::toNativeSeparators(executable)},
                               {firefox ? "allowed_extensions" : "allowed_origins",
                                QJsonArray{firefox ? browser_import::firefox_id : browser_import::chromium_origin}}};
    const auto bytes = QJsonDocument(manifest).toJson();
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
        return false;
#ifdef Q_OS_WIN
    const auto vendor = firefox ? "Mozilla" : family == "edge" ? "Microsoft\\Edge" : "Google\\Chrome";
    QSettings registry(
        QString("HKEY_CURRENT_USER\\Software\\%1\\NativeMessagingHosts\\%2").arg(vendor, browser_import::host_name),
        QSettings::NativeFormat);
    registry.setValue("Default", QDir::toNativeSeparators(manifest_path));
    registry.sync();
    return registry.status() == QSettings::NoError;
#else
    return true;
#endif
}

QString import_code() {
    return QString::number(QRandomGenerator::system()->generate64(), 16).rightJustified(16, '0');
}
#endif

QIcon read_favicon(QByteArray bytes) {
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer);
    reader.setDecideFormatFromContent(true);
    const auto format = reader.format();
    if (format == "svg") {
        // Favicons are self-contained. Do not pass external references to the SVG reader.
        QXmlStreamReader xml(bytes);
        while (!xml.atEnd()) {
            const auto token = xml.readNext();
            if (token == QXmlStreamReader::DTD)
                return {};
            if (token != QXmlStreamReader::StartElement)
                continue;
            if (xml.name() == u"image" || xml.name() == u"feImage")
                return {};
            for (const auto &attribute : xml.attributes())
                if (attribute.name() == u"href" && !attribute.value().startsWith(u'#'))
                    return {};
        }
        if (xml.hasError())
            return {};
    } else if (format != "png" && format != "ico" && format != "gif" && format != "webp" && format != "jpeg") {
        return {};
    }
    const auto size = reader.size();
    if (size.isEmpty() || size.width() > 1024 || size.height() > 1024)
        return {};
    const QSize target(64, 64);
    if (size.width() > target.width() || size.height() > target.height())
        reader.setScaledSize(size.scaled(target, Qt::KeepAspectRatio));
    const auto image = reader.read();
    if (image.isNull())
        return {};
    const auto scaled = image.scaled(target, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    QPixmap icon(target);
    icon.fill(Qt::transparent);
    QPainter painter(&icon);
    painter.drawImage((target.width() - scaled.width()) / 2, (target.height() - scaled.height()) / 2, scaled);
    painter.end();
    return QIcon(icon);
}
#ifdef FORADECK_ENABLE_BROWSER_EXTENSION
QUrl capture_favicon(const QJsonArray &favicons, const int index, const QString &tab) {
    if (index < 0 || index >= favicons.size())
        return {};
    const auto source = favicons.at(index).toString();
    return source.size() <= 32 * 1024 ? foradeck::browser_favicon_url(source, tab) : QUrl{};
}
#endif
}

BrowserTabIcons::BrowserTabIcons(QTreeWidget &tree)
    : tree(tree), web_icon(appearance::icon("web", tree.palette().color(QPalette::PlaceholderText))) {
}

void BrowserTabIcons::set(QTreeWidgetItem &item, const browser_capture_link &link) {
    item.setIcon(0, web_icon);
    if (!link.favicon_data.isEmpty()) {
        const auto icon = read_favicon(link.favicon_data);
        if (!icon.isNull()) {
            item.setIcon(0, icon);
            return;
        }
    }
    const auto source = link.favicon;
    if (source.isEmpty() || !source.isValid())
        return;
    const auto pending_row = QPersistentModelIndex(tree.indexFromItem(&item));
    if (auto found = entries.find(source); found != entries.end()) {
        if (!found->icon.isNull())
            item.setIcon(0, found->icon);
        else if (!found->waiting.isEmpty())
            found->waiting.append(pending_row);
        return;
    }
    entries.insert(source, {{}, {pending_row}});
    QNetworkRequest request(source);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::SameOriginRedirectPolicy);
    request.setAttribute(QNetworkRequest::CookieLoadControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::CookieSaveControlAttribute, QNetworkRequest::Manual);
    request.setAttribute(QNetworkRequest::AuthenticationReuseAttribute, QNetworkRequest::Manual);
    auto *reply = network.get(request);
    constexpr qsizetype icon_limit = 256 * 1024;
    reply->setReadBufferSize(icon_limit + 1);
    QTimer::singleShot(5000, reply, [reply] {
        if (reply->isRunning())
            reply->abort();
    });
    QObject::connect(reply, &QNetworkReply::readyRead, &network, [reply] {
        if (reply->bytesAvailable() > icon_limit)
            reply->abort();
    });
    QObject::connect(reply, &QNetworkReply::finished, &network, [this, source, reply] {
        auto &cached = entries[source];
        if (reply->error() == QNetworkReply::NoError && reply->bytesAvailable() <= icon_limit)
            cached.icon = read_favicon(reply->readAll());
        if (!cached.icon.isNull()) {
            const QSignalBlocker block(&tree);
            for (const auto &index : cached.waiting)
                if (auto *row = tree.itemFromIndex(index))
                    row->setIcon(0, cached.icon);
        }
        cached.waiting.clear();
        reply->deleteLater();
    });
}

#ifdef FORADECK_ENABLE_BROWSER_EXTENSION
bool browser_extension_supported(const QStringView family) {
    return (family == u"firefox" || family == u"chrome" || family == u"edge") && !application_paths::bundled_runtime();
}

QString setup_browser_extension(const app_record &browser) {
    const auto tr = [](const char *text) { return QCoreApplication::translate("BrowserImport", text); };
    const auto family = Application::browser_family(browser);
    if (!browser_extension_supported(family))
        return tr("Use the installed package to connect this browser.");
    const bool firefox = family == "firefox";
    if (!register_host(family))
        return tr("Could not prepare the browser connection.");

    const auto directory = extension_directory();
    const auto addon = directory + "/foradeck.xpi";
    const bool packaged = firefox && QFileInfo(addon).isFile();
    const auto page = firefox            ? QStringLiteral("about:debugging#/runtime/this-firefox")
                      : family == "edge" ? QStringLiteral("edge://extensions")
                                         : QStringLiteral("chrome://extensions");
    auto launch = browser;
    // Keep the active tab and title of each window already in the capture preview.
    launch.arguments = firefox ? QStringLiteral("-new-window ") : QStringLiteral("--new-window ");
    launch.arguments += packaged ? QUrl::fromLocalFile(addon).toString(QUrl::FullyEncoded) : page;
    try {
        desktop_platform::launch_application(launch, Application::launch_mode::launch);
    } catch (const std::exception &) {
        return tr("Could not open the browser.");
    }
    if (packaged)
        return tr("Confirm the Fora.Deck add-on installation in Firefox, then return here.");
    QApplication::clipboard()->setText(QDir::toNativeSeparators(firefox ? directory + "/manifest.json" : directory));
    if (firefox)
        return tr("In Firefox, click Load Temporary Add-on and paste the copied file path.");
    return tr("In the browser, turn on Developer mode, click Load unpacked, and paste the copied folder path.");
}

BrowserCaptureSession::BrowserCaptureSession(QSet<QString> families, received handler)
    : families(std::move(families)), handler(std::move(handler)),
      lock(QDir::temp().absoluteFilePath(browser_import::capture_server_name() + ".lock")) {
    lock.setStaleLockTime(0);
    if (this->families.isEmpty() || !lock.tryLock(0))
        return;
    const auto name = browser_import::capture_server_name();
    server.setSocketOptions(QLocalServer::UserAccessOption);
    server.setMaxPendingConnections(32);
#ifdef Q_OS_UNIX
    QLocalServer::removeServer(name);
#endif
    connect(&server, &QLocalServer::newConnection, this, &BrowserCaptureSession::accept_clients);
    server.listen(name);
}

void BrowserCaptureSession::accept_clients() {
    while (auto *socket = server.nextPendingConnection()) {
        socket->setReadBufferSize(browser_import::message_limit + 2);
        connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
        connect(socket, &QLocalSocket::readyRead, this, [this, socket] { read_client(*socket); });
        QTimer::singleShot(5000, socket, [socket] {
            if (!socket->property("capture_received").toBool() && !socket->property("capture_code").isValid())
                socket->disconnectFromServer();
        });
        read_client(*socket);
    }
}

void BrowserCaptureSession::read_client(QLocalSocket &socket) {
    if (socket.bytesAvailable() > browser_import::message_limit + 1) {
        socket.disconnectFromServer();
        return;
    }
    if (!socket.canReadLine())
        return;
    const auto object = QJsonDocument::fromJson(socket.readLine()).object();
    const auto family = object.value("browser").toString();
    const auto code = socket.property("capture_code").toString();
    if (object.value("version") != 1 || !families.contains(family) || socket.property("capture_received").toBool()) {
        socket.disconnectFromServer();
        return;
    }
    if (code.isEmpty() && object.value("op") == "subscribe_capture") {
        const auto request_code = import_code();
        socket.setProperty("capture_code", request_code);
        socket.setProperty("capture_family", family);
        const QJsonObject request{{"op", "capture"}, {"code", request_code}};
        socket.write(QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n');
        return;
    }
    const auto window_list = object.value("windows");
    if (code.isEmpty() || object.value("op") != "capture_snapshot" || object.value("code").toString() != code ||
        socket.property("capture_family").toString() != family || !window_list.isArray() ||
        window_list.toArray().size() > browser_import::window_limit) {
        socket.disconnectFromServer();
        return;
    }
    QVector<browser_capture_window> windows;
    const auto favicons = object.value("favicons").toArray();
    qsizetype count = 0;
    for (const auto &value : window_list.toArray()) {
        const auto data = value.toObject();
        const auto tabs = data.value("tabs");
        if (!tabs.isArray() || (count += tabs.toArray().size()) > browser_import::result_limit) {
            socket.disconnectFromServer();
            return;
        }
        browser_capture_window window{family,
                                      data.value("title").toString().left(512),
                                      data.value("active_title").toString().left(512),
                                      {},
                                      data.value("truncated").toBool()};
        window.window_id = data.value("window_id").toInteger(-1);
        for (const auto &entry : tabs.toArray()) {
            const auto link = entry.toObject();
            const auto url = link.value("url").toString();
            if (foradeck::valid_workspace_url(url)) {
                const auto favicon = favicons.size() <= browser_import::result_limit
                                         ? capture_favicon(favicons, link.value("favicon").toInt(-1), url)
                                         : QUrl{};
                window.links.append({link.value("title").toString().left(256), url, favicon});
            }
        }
        windows.append(std::move(window));
    }
    socket.setProperty("capture_received", true);
    handler(family, std::move(windows), object.value("truncated").toBool());
}
#endif

QVector<browser_capture_window> import_live_browser_windows(const ui_context &context, QWidget *parent,
                                                            const app_record &browser) {
    using ui_helpers::button;
    using ui_helpers::label;
    const auto tr = [](const char *text) { return QCoreApplication::translate("BrowserImport", text); };
    auto path = foradeck::browser_devtools_file(browser);
    if (path.isEmpty())
        return {};
    const auto family = Application::browser_family(browser);
    const auto settings_page = family == "edge"    ? QStringLiteral("edge://inspect")
                               : family == "brave" ? QStringLiteral("brave://inspect")
                                                   : QStringLiteral("chrome://inspect/#remote-debugging");
    QDialog dialog(parent);
    dialog.setWindowTitle(tr("Live browser tabs"));
    ui_helpers::prepare_dialog(&dialog, context, {560, 260}, {360, 220});
    auto *layout = new QVBoxLayout(&dialog);
    auto *instructions =
        label(tr("Enable remote debugging in %1 and approve the connection if the browser asks.").arg(settings_page),
              "muted");
    instructions->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(instructions);
    auto *browse = button(tr("Choose DevToolsActivePort file…"), "quiet", "folder");
    layout->addWidget(browse, 0, Qt::AlignLeft);
    auto *status = label({}, "muted");
    layout->addWidget(status, 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    auto *read = button(tr("Read live tabs"), "primary", "workspaces");
    buttons->addButton(read, QDialogButtonBox::ActionRole);
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    QVector<browser_capture_window> windows;
    std::stop_source stop;
    auto *watcher = new QFutureWatcher<QVector<browser_capture_window>>(&dialog);
    const auto start = [&] {
        if (!QFileInfo(path).isFile()) {
            status->setText(tr("No DevTools connection file found. If you use a custom browser data folder, choose its "
                               "DevToolsActivePort file."));
            return;
        }
        read->setEnabled(false);
        browse->setEnabled(false);
        status->setText(tr("Waiting for the browser to allow the connection…"));
        stop = std::stop_source{};
        watcher->setFuture(QtConcurrent::run(
            [path, family, token = stop.get_token()] { return foradeck::read_browser_devtools(path, family, token); }));
    };
    QObject::connect(read, &QPushButton::clicked, &dialog, start);
    QObject::connect(browse, &QPushButton::clicked, &dialog, [&] {
        const auto selected =
            QFileDialog::getOpenFileName(&dialog, tr("Choose DevToolsActivePort file"), QFileInfo(path).absolutePath());
        if (!selected.isEmpty()) {
            path = selected;
            start();
        }
    });
    QObject::connect(watcher, &QFutureWatcherBase::finished, &dialog, [&] {
        windows = watcher->result();
        read->setEnabled(true);
        browse->setEnabled(true);
        if (windows.isEmpty())
            status->setText(
                tr("No live web tabs were returned. Check the browser's remote debugging setting and retry."));
        else
            dialog.accept();
    });
    if (QFileInfo(path).isFile())
        QTimer::singleShot(0, &dialog, start);
    const auto accepted = dialog.exec() == QDialog::Accepted;
    stop.request_stop();
    return accepted ? windows : QVector<browser_capture_window>{};
}

QStringList import_browser_links(const ui_context &context, QWidget *parent, const app_record browser,
                                 const qsizetype limit, const QString profile) {
    using ui_helpers::button;
    using ui_helpers::label;
    const auto tr = [](const char *text) { return QCoreApplication::translate("BrowserImport", text); };
    QDialog dialog(parent);
    dialog.setObjectName("browser_import_dialog");
    dialog.setWindowTitle(tr("From browser"));
    ui_helpers::prepare_dialog(&dialog, context, {650, 490}, {370, 330});
    auto *layout = new QVBoxLayout(&dialog);
    auto *title = label(tr("Choose links from %1").arg(browser.name), "heading");
    layout->addWidget(title);
    auto *saved_tabs = button(tr("Read saved tabs"), nullptr, "workspaces");
    saved_tabs->setObjectName("read_saved_browser_tabs");
    auto *sources = new QHBoxLayout;
    sources->addWidget(saved_tabs);
    auto *live_tabs = button(tr("Read live tabs"), nullptr, "workspaces");
    live_tabs->setVisible(!foradeck::browser_devtools_file(browser).isEmpty());
    sources->addWidget(live_tabs);
    sources->addStretch();
    layout->addLayout(sources);
    auto *status = label({}, "muted");
#ifdef FORADECK_ENABLE_BROWSER_EXTENSION
    const auto family = Application::browser_family(browser);
    const bool supports_extension = browser_extension_supported(family);
    QLabel *instructions = nullptr;
    QWidget *connection_panel = nullptr;
    QString code;
    QLocalServer server;
    if (supports_extension) {
        instructions = label(tr("Open the Fora.Deck extension in the profile to import from. Paste this code, "
                                "then choose tabs or bookmarks."),
                             "muted");
        layout->addWidget(instructions);
        connection_panel = new QWidget;
        auto *connection_form = new QVBoxLayout(connection_panel);
        connection_form->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(connection_panel);
        code = import_code();
        auto *pairing = new QLineEdit(code);
        pairing->setObjectName("browser_import_code");
        pairing->setReadOnly(true);
        ui_helpers::field(connection_form, tr("Import code"), pairing);
        auto *copy = button(tr("Copy code"), nullptr, "copy");
        auto *setup = button(tr("Connect to browser"), "quiet", "settings");
        auto *tools = new QHBoxLayout;
        tools->addWidget(copy);
        tools->addWidget(setup);
        tools->addStretch();
        connection_form->addLayout(tools);
        QObject::connect(copy, &QPushButton::clicked, &dialog, [code, pairing] {
            QApplication::clipboard()->setText(code);
            pairing->setFocus();
            pairing->selectAll();
        });
        QObject::connect(setup, &QPushButton::clicked, &dialog,
                         [browser, status] { status->setText(setup_browser_extension(browser)); });
        status->setText(tr("Waiting for browser…"));
        server.setSocketOptions(QLocalServer::UserAccessOption);
        if (!server.listen(browser_import::server_name(code))) {
            status->setText(tr("Could not start the import. You can still paste links into the set."));
            connection_panel->setEnabled(false);
        }
    }
#endif
    layout->addWidget(status);

    auto *links = new QTreeWidget;
    links->setObjectName("browser_import_links");
    links->setAccessibleName(tr("Links from browser"));
    links->setHeaderLabels({tr("Title"), tr("Web address")});
    links->setRootIsDecorated(false);
    links->setUniformRowHeights(true);
    links->setAlternatingRowColors(true);
    links->header()->setSectionResizeMode(QHeaderView::Stretch);
    links->hide();
    layout->addWidget(links, 1);
    BrowserTabIcons tab_icons(*links);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    auto *add = button(tr("Add selected links"), "primary", "add");
    buttons->addButton(add, QDialogButtonBox::AcceptRole);
    add->setEnabled(false);
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    QString source;
    bool truncated = false;
    const auto selected_urls = [links] {
        QStringList urls;
        for (int index = 0; index < links->topLevelItemCount(); ++index) {
            const auto *item = links->topLevelItem(index);
            if (item->checkState(0) == Qt::Checked)
                urls.append(item->text(1));
        }
        return urls;
    };
    const auto update_status = [&] {
        const auto urls = selected_urls();
        const auto issue = urls.size() > limit ? tr("Select up to %1 more links for this set.").arg(limit)
                           : urls.isEmpty()    ? QString{}
                                               : foradeck::workspace_browser_set_issue({false, urls});
        add->setEnabled(!urls.isEmpty() && issue.isEmpty());
        auto text = tr("%1 · %2 selected").arg(source).arg(urls.size());
        if (truncated)
            text += '\n' + tr("This preview reached its limit.");
        if (!issue.isEmpty())
            text += '\n' + issue;
        status->setText(text);
    };
    QObject::connect(links, &QTreeWidget::itemChanged, &dialog, update_status);
    const auto show_links = [&](const QVector<browser_capture_link> &entries, const QString &label,
                                const bool limited) {
        const QSignalBlocker blocked(links);
        links->clear();
        for (const auto &entry : entries) {
            const auto caption = entry.title.simplified().left(256);
            auto *row = new QTreeWidgetItem(links, {caption.isEmpty() ? QUrl(entry.url).host() : caption, entry.url});
            tab_icons.set(*row, entry);
            row->setToolTip(0, caption.toHtmlEscaped());
            row->setToolTip(1, entry.url.toHtmlEscaped());
            row->setCheckState(0, Qt::Unchecked);
        }
        source = label;
        truncated = limited;
        links->show();
        links->setCurrentItem(links->topLevelItem(0));
        update_status();
    };
    bool reading_saved = false;
    const auto show_latest = [&](const QVector<browser_capture_window> &windows) {
        const auto latest = std::ranges::min_element(windows, foradeck::newer_browser_window);
        if (latest == windows.cend())
            return;
        const auto caption = latest->source == browser_capture_source::devtools ? tr("Open tabs") : tr("Saved tabs");
        show_links(latest->links, caption, latest->truncated);
    };
    auto *watcher = new QFutureWatcher<QVector<browser_capture_window>>(&dialog);
    QObject::connect(saved_tabs, &QPushButton::clicked, &dialog, [&] {
        saved_tabs->setEnabled(false);
        links->hide();
        add->setEnabled(false);
        reading_saved = true;
        status->setText(tr("Reading saved browser tabs…"));
        watcher->setFuture(
            QtConcurrent::run([browser, profile] { return foradeck::saved_browser_windows(browser, profile); }));
    });
    QObject::connect(watcher, &QFutureWatcherBase::finished, &dialog, [&] {
        saved_tabs->setEnabled(true);
        if (!reading_saved)
            return;
        reading_saved = false;
        auto result = watcher->result();
        if (result.isEmpty()) {
            status->setText(
                tr("No readable saved tabs were found for this browser. You can paste links into the set."));
            return;
        }
        show_latest(result);
    });
    QObject::connect(live_tabs, &QPushButton::clicked, &dialog, [&] {
        auto result = import_live_browser_windows(context, &dialog, browser);
        if (!result.isEmpty()) {
            reading_saved = false;
            show_latest(result);
        }
    });
#ifdef FORADECK_ENABLE_BROWSER_EXTENSION
    QObject::connect(&server, &QLocalServer::newConnection, &dialog, [&] {
        while (auto *socket = server.nextPendingConnection()) {
            socket->setReadBufferSize(browser_import::message_limit + 1);
            QObject::connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
            QTimer::singleShot(4000, socket, [socket] { socket->disconnectFromServer(); });
            const auto read = [&, socket] {
                if (!socket->canReadLine() && socket->bytesAvailable() <= browser_import::message_limit)
                    return;
                const auto respond = [socket](const char *reply) {
                    socket->write(reply);
                    socket->disconnectFromServer();
                };
                if (!server.isListening() || socket->bytesAvailable() > browser_import::message_limit) {
                    respond("{\"status\":\"size\"}\n");
                    return;
                }
                const auto payload = QJsonDocument::fromJson(socket->readLine()).object();
                if (payload.value("code").toString() != code || payload.value("version").toInt() != 1 ||
                    payload.value("browser").toString() != family) {
                    respond("{\"status\":\"profile\"}\n");
                    return;
                }
                const auto kind = payload.value("source").toString();
                const auto received = payload.value("links").toArray();
                if ((kind != "tabs" && kind != "window_tabs" && kind != "bookmarks") ||
                    received.size() > browser_import::result_limit) {
                    respond("{\"status\":\"invalid\"}\n");
                    return;
                }
                QVector<browser_capture_link> entries;
                for (const auto &entry : received) {
                    const auto link = entry.toObject();
                    const auto url = link.value("url").toString();
                    if (!foradeck::valid_workspace_url(url))
                        continue;
                    entries.append({link.value("title").toString().left(256), url, {}});
                }
                if (entries.isEmpty()) {
                    status->setText(tr("The browser returned no matching web links. Try another source."));
                    respond("{\"status\":\"empty\"}\n");
                    return;
                }
                const auto import_source = kind == "window_tabs" ? tr("Tabs in this window")
                                           : kind == "tabs"      ? tr("Open tabs")
                                                                 : tr("Bookmarks");
                respond("{\"status\":\"ok\"}\n");
                server.close();
                reading_saved = false;
                connection_panel->hide();
                instructions->setText(tr("Check the links to add. They will be saved as a snapshot."));
                show_links(entries, import_source, payload.value("truncated").toBool());
                links->setFocus();
            };
            QObject::connect(socket, &QLocalSocket::readyRead, &dialog, read);
            read();
        }
    });
#endif
    return dialog.exec() == QDialog::Accepted && add->isEnabled() ? selected_urls() : QStringList{};
}
