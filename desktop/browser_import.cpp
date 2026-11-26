#include <QApplication>
#include <QClipboard>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QLocalServer>
#include <QLocalSocket>
#include <QRandomGenerator>
#include <QSaveFile>
#include <QSettings>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QTimer>
#include <QTreeWidget>

#include "ApplicationPaths.h"
#include "browser_import.h"
#include "browser_import_protocol.h"
#include "PlatformIntegration.h"
#include "UiHelpers.h"
#include "WorkspaceTypes.h"

namespace {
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
}

QStringList import_browser_links(const ui_context &context, QWidget *parent, const QString &family,
                                 const QString &browser_name, const qsizetype limit, const browser_import_scope scope) {
    using ui_helpers::button;
    using ui_helpers::field;
    using ui_helpers::label;
    const auto tr = [](const char *text) { return QCoreApplication::translate("BrowserImport", text); };
    QDialog dialog(parent);
    dialog.setObjectName("browser_import_dialog");
    dialog.setWindowTitle(tr("From browser"));
    ui_helpers::prepare_dialog(&dialog, context, {650, 490}, {370, 330});
    auto *layout = new QVBoxLayout(&dialog);
    auto *title = label(tr("Choose links from %1").arg(browser_name), "heading");
    layout->addWidget(title);
    const bool window_only = scope == browser_import_scope::window;
    auto *instructions =
        label(window_only ? tr("Open the Fora.Deck extension in the window you want to save. Paste this code "
                               "and choose Tabs in this window.")
                          : tr("Open the Fora.Deck extension in the profile to import from. Paste this code, "
                               "then choose tabs or bookmarks."),
              "muted");
    layout->addWidget(instructions);
    auto *connection_panel = new QWidget;
    auto *connection_form = new QVBoxLayout(connection_panel);
    connection_form->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(connection_panel);
    const auto code = QString::number(QRandomGenerator::system()->generate64(), 16).rightJustified(16, '0');
    auto *pairing = new QLineEdit(code);
    pairing->setObjectName("browser_import_code");
    pairing->setReadOnly(true);
    field(connection_form, tr("Import code"), pairing);
    auto *copy = button(tr("Copy code"), nullptr, "copy");
    auto *setup = button(tr("Set up extension…"), "quiet", "settings");
    auto *tools = new QHBoxLayout;
    tools->addWidget(copy);
    tools->addWidget(setup);
    tools->addStretch();
    connection_form->addLayout(tools);
    auto *status = label(tr("Waiting for browser…"), "muted");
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
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    auto *add = button(tr("Add selected links"), "primary", "add");
    buttons->addButton(add, QDialogButtonBox::AcceptRole);
    add->setEnabled(false);
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(copy, &QPushButton::clicked, &dialog, [=] {
        QApplication::clipboard()->setText(code);
        pairing->setFocus();
        pairing->selectAll();
    });
    QObject::connect(setup, &QPushButton::clicked, &dialog, [&, setup] {
        if (application_paths::bundled_runtime()) {
            status->setText(
                tr("Browser import setup is available with the installed package. You can paste links here."));
            return;
        }
        if (!register_host(family)) {
            status->setText(tr("Could not set up the browser connection. You can still paste links into the set."));
            return;
        }
        const auto path = extension_directory();
        const auto page = family == "firefox" ? QStringLiteral("about:debugging#/runtime/this-firefox")
                          : family == "edge"  ? QStringLiteral("edge://extensions")
                                              : QStringLiteral("chrome://extensions");
        if (family == "firefox")
            status->setText(
                tr("In %1, choose Load Temporary Add-on and open manifest.json in the extension folder.").arg(page));
        else
            status->setText(
                tr("In %1, enable Developer mode, choose Load unpacked and select the extension folder.").arg(page));
        setup->setToolTip(QDir::toNativeSeparators(path));
        desktop_platform::open_url(QUrl::fromLocalFile(path));
    });

    QLocalServer server;
    server.setSocketOptions(QLocalServer::UserAccessOption);
    if (!server.listen(browser_import::server_name(code))) {
        status->setText(tr("Could not start the import. You can still paste links into the set."));
        connection_panel->setEnabled(false);
    }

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
            text += '\n' + tr("This preview reached its limit. Narrow the bookmark search or import another batch.");
        if (!issue.isEmpty())
            text += '\n' + issue;
        status->setText(text);
    };
    QObject::connect(links, &QTreeWidget::itemChanged, &dialog, update_status);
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
                if (window_only && kind != "window_tabs") {
                    respond("{\"status\":\"current_window\"}\n");
                    return;
                }
                if ((kind != "tabs" && kind != "window_tabs" && kind != "bookmarks") ||
                    received.size() > browser_import::result_limit) {
                    respond("{\"status\":\"invalid\"}\n");
                    return;
                }
                const QSignalBlocker blocked(links);
                QStringList available;
                for (const auto &entry : received) {
                    const auto link = entry.toObject();
                    const auto url = link.value("url").toString();
                    if (!foradeck::valid_workspace_url(url))
                        continue;
                    const auto caption = link.value("title").toString().simplified().left(256);
                    auto *row = new QTreeWidgetItem(links, {caption.isEmpty() ? QUrl(url).host() : caption, url});
                    row->setToolTip(0, caption.toHtmlEscaped());
                    row->setToolTip(1, url.toHtmlEscaped());
                    row->setCheckState(0, Qt::Unchecked);
                    available.append(url);
                }
                if (!links->topLevelItemCount()) {
                    status->setText(tr("The browser returned no matching web links. Try another source."));
                    respond("{\"status\":\"empty\"}\n");
                    return;
                }
                source = kind == "window_tabs" ? tr("Tabs in this window")
                         : kind == "tabs"      ? tr("Open tabs")
                                               : tr("Bookmarks");
                truncated = payload.value("truncated").toBool();
                if (window_only && !truncated && available.size() <= limit &&
                    foradeck::workspace_browser_set_issue({false, available}).isEmpty())
                    for (int index = 0; index < links->topLevelItemCount(); ++index)
                        links->topLevelItem(index)->setCheckState(0, Qt::Checked);
                respond("{\"status\":\"ok\"}\n");
                server.close();
                connection_panel->hide();
                instructions->setText(window_only
                                          ? tr("Review the tabs to save. Clear any links you want to leave out.")
                                          : tr("Check the links to add. They will be saved as a snapshot."));
                links->show();
                links->setCurrentItem(links->topLevelItem(0));
                links->setFocus();
                update_status();
            };
            QObject::connect(socket, &QLocalSocket::readyRead, &dialog, read);
            read();
        }
    });
    return dialog.exec() == QDialog::Accepted && add->isEnabled() ? selected_urls() : QStringList{};
}
