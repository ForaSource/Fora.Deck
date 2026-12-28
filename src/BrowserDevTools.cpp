#include <algorithm>
#include <optional>
#include <QCryptographicHash>
#include <QDeadlineTimer>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QTcpSocket>
#include <QtEndian>
#include <QTimer>

#include "BrowserImportProtocol.h"
#include "BrowserSession.h"
#include "WorkspaceTypes.h"

namespace {
constexpr qsizetype message_limit = 1024 * 1024;
constexpr int favicon_fallback_budget_ms = 750;

struct devtools_connection {
    quint16 port;
    QByteArray path;
};

QJsonArray discovery_targets(const quint16 port, const std::stop_token stop) {
    if (stop.stop_requested())
        return {};
    QNetworkAccessManager network;
    network.setProxy(QNetworkProxy::NoProxy);
    const QUrl url(QStringLiteral("http://127.0.0.1:%1/json/list").arg(port));
    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    auto *reply = network.get(request);
    reply->setReadBufferSize(message_limit + 1);
    QEventLoop loop;
    QTimer::singleShot(1000, &loop, [&] { reply->abort(); });
    QObject::connect(reply, &QNetworkReply::readyRead, &loop, [&] {
        if (reply->bytesAvailable() > message_limit)
            reply->abort();
    });
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    if (!reply->isFinished())
        loop.exec();
    if (reply->error() != QNetworkReply::NoError || reply->bytesAvailable() > message_limit)
        return {};
    return QJsonDocument::fromJson(reply->readAll()).array();
}

QString chromium_profile_directory(const QString &connection_file) {
    const QDir root = QFileInfo(connection_file).absoluteDir();
    QFile state(root.filePath("Local State"));
    QString name = "Default";
    if (state.open(QIODevice::ReadOnly) && state.size() <= 8 * 1024 * 1024)
        name = QJsonDocument::fromJson(state.readAll())
                   .object()
                   .value("profile")
                   .toObject()
                   .value("last_used")
                   .toString(name);
    if (name.isEmpty() || name == "." || name == ".." || name.contains('/') || name.contains('\\'))
        return {};
    return root.filePath(name);
}

std::optional<devtools_connection> connection_info(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 1024)
        return {};
    bool valid_port = false;
    const auto port = file.readLine(16).trimmed().toUShort(&valid_port);
    const auto target = file.readLine(1009).trimmed();
    static const QRegularExpression valid_target(QStringLiteral("\\A/devtools/browser/[a-zA-Z0-9_-]+\\z"));
    if (!valid_port || !port || !file.atEnd() || !valid_target.match(QString::fromLatin1(target)).hasMatch())
        return {};
    return devtools_connection{port, target};
}

// The local Chromium endpoint uses an unextended RFC 6455 connection for JSON messages.
class DevToolsConnection {
public:
    explicit DevToolsConnection(std::stop_token stop) : stop(stop) {}

    bool open(const devtools_connection &endpoint) {
        if (!connect_socket(endpoint.port))
            return false;

        QByteArray nonce(16, Qt::Uninitialized);
        for (char &byte : nonce)
            byte = static_cast<char>(QRandomGenerator::system()->generate() & 0xff);
        const auto key = nonce.toBase64();
        const auto expected =
            QCryptographicHash::hash(key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11", QCryptographicHash::Sha1).toBase64();
        const auto request = "GET " + endpoint.path +
                             " HTTP/1.1\r\nHost: 127.0.0.1:" + QByteArray::number(endpoint.port) +
                             "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"
                             "Sec-WebSocket-Key: " +
                             key + "\r\n\r\n";
        if (!send_bytes(request))
            return false;

        const auto status = read_line();
        if (!status.startsWith("HTTP/1.1 101 "))
            return false;
        qsizetype header_size = status.size();
        bool accepted = false;
        while (header_size < 16 * 1024) {
            const auto line = read_line();
            if (line == "\r\n")
                return accepted;
            if (line.isEmpty())
                return false;
            header_size += line.size();
            const auto separator = line.indexOf(':');
            if (separator > 0 && line.first(separator).trimmed().toLower() == "sec-websocket-accept")
                accepted = line.sliced(separator + 1).trimmed() == expected;
        }
        return false;
    }

    void limit_remaining_time(const int budget_ms) {
        if (deadline.remainingTime() > budget_ms)
            deadline.setRemainingTime(budget_ms);
    }

    bool can_request() const { return !stop.stop_requested() && !deadline.hasExpired(); }

    QJsonObject request(const QString &method, const QJsonObject &params = {}, const QString &session = {}) {
        const auto id = ++last_id;
        QJsonObject command{{"id", id}, {"method", method}, {"params", params}};
        if (!session.isEmpty())
            command.insert("sessionId", session);
        const auto payload = QJsonDocument(command).toJson(QJsonDocument::Compact);
        if (!send_frame(1, payload))
            return {};
        while (!deadline.hasExpired()) {
            const auto message = read_message();
            if (!message)
                return {};
            const auto object = QJsonDocument::fromJson(*message).object();
            if (object.value("id").toInt() == id)
                return object.value("result").toObject();
        }
        return {};
    }

private:
    QTcpSocket socket;
    QDeadlineTimer deadline{30000};
    std::stop_token stop;
    int last_id = 0;

    bool connect_socket(const quint16 port) {
        if (stop.stop_requested())
            return false;
        socket.setProxy(QNetworkProxy::NoProxy);
        socket.setReadBufferSize(message_limit + 16 * 1024);
        QEventLoop connection;
        QObject::connect(&socket, &QTcpSocket::connected, &connection, &QEventLoop::quit);
        QObject::connect(&socket, &QTcpSocket::errorOccurred, &connection, &QEventLoop::quit);
        socket.connectToHost(QHostAddress::LocalHost, port);
        if (!stop.stop_requested() && (socket.state() == QAbstractSocket::HostLookupState ||
                                       socket.state() == QAbstractSocket::ConnectingState)) {
            // waitForConnected() aborts the attempt on each timeout, so let Qt advance it in the event loop.
            QTimer cancel_check;
            cancel_check.setTimerType(Qt::PreciseTimer);
            QObject::connect(&cancel_check, &QTimer::timeout, &connection, [&] {
                if (stop.stop_requested())
                    connection.quit();
            });
            cancel_check.start(250);
            QTimer::singleShot(3000, Qt::PreciseTimer, &connection, &QEventLoop::quit);
            connection.exec();
        }
        if (socket.state() == QAbstractSocket::ConnectedState && !stop.stop_requested())
            return true;
        socket.abort();
        return false;
    }

    bool wait_for_input() {
        while (!stop.stop_requested() && !deadline.hasExpired() && socket.state() == QAbstractSocket::ConnectedState)
            if (socket.waitForReadyRead(static_cast<int>(qMin<qint64>(250, deadline.remainingTime()))))
                return true;
        return false;
    }

    bool send_bytes(const QByteArray &bytes) {
        if (stop.stop_requested() || deadline.hasExpired() || socket.write(bytes) != bytes.size())
            return false;
        while (socket.bytesToWrite() > 0) {
            const auto remaining = deadline.remainingTime();
            if (stop.stop_requested() || remaining <= 0 || socket.state() != QAbstractSocket::ConnectedState)
                return false;
            if (!socket.waitForBytesWritten(static_cast<int>(qMin<qint64>(250, remaining))) &&
                socket.error() != QAbstractSocket::SocketTimeoutError)
                return false;
        }
        return true;
    }

    QByteArray read_line() {
        while (!socket.canReadLine()) {
            if (socket.bytesAvailable() > 16 * 1024 || !wait_for_input())
                return {};
        }
        return socket.readLine(16 * 1024 + 1);
    }

    QByteArray read_bytes(const qsizetype count) {
        QByteArray bytes;
        while (bytes.size() < count) {
            if (stop.stop_requested() || deadline.hasExpired())
                return {};
            if (!socket.bytesAvailable() && !wait_for_input())
                return {};
            const auto chunk = socket.read(count - bytes.size());
            if (chunk.isEmpty())
                return {};
            bytes.append(chunk);
        }
        return bytes;
    }

    bool send_frame(const quint8 opcode, const QByteArray &payload) {
        if (payload.size() > 65535)
            return false;
        QByteArray frame;
        frame.reserve(8 + payload.size());
        frame.append(static_cast<char>(0x80 | opcode));
        if (payload.size() < 126) {
            frame.append(static_cast<char>(0x80 | payload.size()));
        } else {
            frame.append(static_cast<char>(0x80 | 126));
            char size[2];
            qToBigEndian<quint16>(payload.size(), size);
            frame.append(size, 2);
        }
        char mask[4];
        qToLittleEndian<quint32>(QRandomGenerator::system()->generate(), mask);
        frame.append(mask, 4);
        for (qsizetype index = 0; index < payload.size(); ++index)
            frame.append(static_cast<char>(payload[index] ^ mask[index % 4]));
        return send_bytes(frame);
    }

    std::optional<QByteArray> read_message() {
        QByteArray message;
        bool continuation = false;
        while (!deadline.hasExpired()) {
            const auto header = read_bytes(2);
            if (header.size() != 2)
                return {};
            const auto first = static_cast<quint8>(header[0]);
            const auto second = static_cast<quint8>(header[1]);
            const auto opcode = first & 0x0f;
            const bool last = first & 0x80;
            if ((first & 0x70) || (second & 0x80))
                return {};
            quint64 size = second;
            if (second >= 126) {
                const auto expected = second == 126 ? 2 : 8;
                const auto extended = read_bytes(expected);
                if (extended.size() != expected)
                    return {};
                size =
                    second == 126 ? qFromBigEndian<quint16>(extended.data()) : qFromBigEndian<quint64>(extended.data());
            }
            if (size > static_cast<quint64>(message_limit - message.size()) || (opcode >= 8 && (!last || size > 125)))
                return {};
            const auto payload = read_bytes(static_cast<qsizetype>(size));
            if (payload.size() != static_cast<qsizetype>(size))
                return {};
            if (opcode == 9) {
                if (!send_frame(10, payload))
                    return {};
                continue;
            }
            if (opcode == 10)
                continue;
            if (opcode != (continuation ? 0 : 1))
                return {};
            message.append(payload);
            if (last)
                return message;
            continuation = true;
        }
        return {};
    }
};

QUrl declared_favicon(DevToolsConnection &connection, const QString &target, const QString &page) {
    const auto session = connection.request("Target.attachToTarget", {{"targetId", target}, {"flatten", true}})
                             .value("sessionId")
                             .toString();
    if (session.isEmpty())
        return {};
    const auto document = connection.request("DOM.getDocument", {{"depth", 0}}, session).value("root").toObject();
    QUrl icon;
    if (document.value("documentURL").toString() == page) {
        const auto nodes =
            connection
                .request("DOM.querySelectorAll",
                         {{"nodeId", document.value("nodeId")}, {"selector", "link[rel~='icon' i][href]"}}, session)
                .value("nodeIds")
                .toArray();
        if (!nodes.isEmpty()) {
            const auto attributes = connection.request("DOM.getAttributes", {{"nodeId", nodes.last()}}, session)
                                        .value("attributes")
                                        .toArray();
            for (qsizetype index = 0; index + 1 < attributes.size(); index += 2)
                if (attributes[index] == "href") {
                    const auto base = document.value("baseURL").toString(page);
                    icon = QUrl(base).resolved(QUrl(attributes[index + 1].toString(), QUrl::StrictMode));
                    break;
                }
        }
    }
    connection.request("Target.detachFromTarget", {{"sessionId", session}});
    return foradeck::browser_favicon_url(icon.toString(QUrl::FullyEncoded), page);
}
}

browser_session_detail::devtools_snapshot browser_session_detail::devtools_windows(
    const QJsonArray &targets, const QJsonArray &discovery, const QString &context, const QString &family,
    const std::function<int(const QString &)> &window_for_target, const std::stop_token stop) {
    if (context.isEmpty())
        return {};
    // Chromium orders /json/list by last activity. Only use its order and icons for pages independently
    // verified against the default context. Window IDs and the order of Target.getTargets carry no recency.
    QHash<QString, qsizetype> ranks;
    for (qsizetype i = 0; i < discovery.size(); ++i) {
        if (stop.stop_requested())
            return {};
        const auto item = discovery.at(i).toObject();
        const auto id = item.value("id").toString();
        if (item.value("type") == "page" && !id.isEmpty())
            ranks.insert(id, ranks.contains(id) ? discovery.size() : i);
    }
    struct page {
        qsizetype index;
        qsizetype rank;
        qsizetype group = -1;
    };
    QVector<page> pages;
    bool complete_order = true;
    for (qsizetype i = 0; i < targets.size(); ++i) {
        if (stop.stop_requested())
            return {};
        const auto object = targets.at(i).toObject();
        const auto url = object.value("url").toString();
        const auto id = object.value("targetId").toString();
        if (id.isEmpty() || object.value("type") != "page" || !object.value("subtype").toString().isEmpty() ||
            object.value("browserContextId") != context || !foradeck::valid_workspace_url(url))
            continue;
        auto rank = ranks.value(id, discovery.size());
        if (rank == discovery.size() || discovery.at(rank).toObject().value("url") != url) {
            rank = discovery.size();
            complete_order = false;
        }
        pages.append({i, rank});
    }
    std::stable_sort(pages.begin(), pages.end(), [](const page &a, const page &b) { return a.rank < b.rank; });
    bool limited = pages.size() > browser_import::result_limit;
    if (limited)
        pages.resize(browser_import::result_limit);
    devtools_snapshot result;
    QHash<int, qsizetype> groups;
    for (auto &tab : pages) {
        if (stop.stop_requested())
            return {};
        const auto object = targets.at(tab.index).toObject();
        const auto number = window_for_target(object.value("targetId").toString());
        if (number < 0) {
            limited = true;
            complete_order = false;
            continue;
        }
        tab.group = groups.value(number, -1);
        if (tab.group >= 0)
            continue;
        if (result.windows.size() == browser_import::window_limit) {
            limited = true;
            continue;
        }
        tab.group = result.windows.size();
        groups.insert(number, tab.group);
        auto &window = result.windows.emplaceBack();
        window.family = family;
        window.source = browser_capture_source::devtools;
        window.window_id = number;
        window.title = object.value("title").toString().left(256);
        result.target_ids.emplaceBack();
    }
    // Other Chromium-based browsers need not preserve Chrome's discovery ordering.
    if (!result.windows.isEmpty() && complete_order && family == "chrome")
        result.windows.front().was_active = true;
    else if (result.windows.size() > 1)
        limited = true;
    // Preserve each window's original tab order, including repeated URLs and their individual icon lookups.
    std::ranges::sort(pages, {}, &page::index);
    for (const auto &tab : std::as_const(pages)) {
        if (stop.stop_requested())
            return {};
        if (tab.group < 0)
            continue;
        const auto object = targets.at(tab.index).toObject();
        const auto url = object.value("url").toString();
        const auto icon =
            tab.rank < discovery.size() ? discovery.at(tab.rank).toObject().value("faviconUrl").toString() : QString{};
        auto &window = result.windows[tab.group];
        window.truncated = limited;
        window.links.append(
            {object.value("title").toString().left(256), url, foradeck::browser_favicon_url(icon, url)});
        result.target_ids[tab.group].append(object.value("targetId").toString());
    }
    return result;
}

QVector<browser_capture_window> foradeck::read_browser_devtools(const QString &connection_file, const QString &family,
                                                                const std::stop_token stop) {
    const auto endpoint = connection_info(connection_file);
    if (!endpoint)
        return {};
    DevToolsConnection connection(stop);
    if (!connection.open(*endpoint))
        return {};
    const auto context = connection.request("Target.getBrowserContexts").value("defaultBrowserContextId").toString();
    if (context.isEmpty())
        return {};
    const auto targets = connection.request("Target.getTargets").value("targetInfos").toArray();
    if (targets.isEmpty())
        return {};
    auto [result, ids] = browser_session_detail::devtools_windows(
        targets, discovery_targets(endpoint->port, stop), context, family,
        [&](const QString &id) {
            return connection.request("Browser.getWindowForTarget", {{"targetId", id}}).value("windowId").toInt(-1);
        },
        stop);
    if (result.isEmpty() || stop.stop_requested())
        return {};
    const auto profile = chromium_profile_directory(connection_file);
    auto remaining = load_browser_favicons(profile, family, result, stop);
    // The preview already has its tabs. Bound optional DOM lookups even when the browser is busy.
    connection.limit_remaining_time(favicon_fallback_budget_ms);
    for (qsizetype index = 0; index < result.size() && connection.can_request(); ++index) {
        auto &group = result[index];
        for (qsizetype tab = 0; tab < group.links.size() && connection.can_request(); ++tab) {
            auto &link = group.links[tab];
            if (link.favicon.isEmpty() && link.favicon_data.isEmpty()) {
                auto icon = declared_favicon(connection, ids[index][tab], link.url);
                if (icon.scheme() == "data") {
                    const auto size = icon.toEncoded().size();
                    if (size > remaining)
                        continue;
                    remaining -= size;
                }
                link.favicon = std::move(icon);
            }
        }
    }
    return result;
}
