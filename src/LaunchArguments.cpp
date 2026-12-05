#include <algorithm>
#include <QDeadlineTimer>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QThread>
#include <QTimer>
#include <stdexcept>
#include <utility>

#include "LaunchArguments.h"

std::vector<std::string> foradeck::split_launch_arguments(const std::string_view arguments) {
    if (arguments.find('\0') != std::string_view::npos) {
        throw std::invalid_argument("Application arguments contain a null character");
    }
    std::vector<std::string> result;
    std::string argument;
    char quote = 0;
    bool started = false;
    for (std::size_t index = 0; index < arguments.size(); ++index) {
        const char character = arguments[index];
        if (character == '\\' && quote != '\'') {
            if (++index == arguments.size()) {
                throw std::invalid_argument("Application arguments end with an escape");
            }
            const char escaped = arguments[index];
            if (quote == '"' && escaped != '"' && escaped != '\\' && escaped != '$' && escaped != '`' &&
                escaped != '\n') {
                argument.push_back('\\');
            }
            if (escaped != '\n') {
                argument.push_back(escaped);
                started = true;
            }
        } else if (quote != 0) {
            if (character == quote) {
                quote = 0;
            } else {
                argument.push_back(character);
            }
        } else if (character == '\'' || character == '"') {
            quote = character;
            started = true;
        } else if (character == ' ' || character == '\t' || character == '\n' || character == '\r') {
            if (started) {
                result.push_back(std::move(argument));
                argument.clear();
                started = false;
            }
        } else {
            argument.push_back(character);
            started = true;
        }
    }
    if (quote != 0) {
        throw std::invalid_argument("Application arguments contain an unterminated quote");
    }
    if (started) {
        result.push_back(std::move(argument));
    }
    return result;
}

namespace {
constexpr qint64 startup_request_limit = 16384;
constexpr qint64 startup_acknowledgement_limit = 32;

bool valid_startup_request(const QJsonObject &request) {
    const auto command = request.value("command").toString();
    if (command == "show" || command == "overlay")
        return true;
    bool valid = false;
    const auto id = request.value("id").toString().toLongLong(&valid);
    return (command == "launch" || command == "scenario") && valid && id > 0;
}
}

std::optional<QJsonObject> foradeck::startup_request(const QStringList &arguments, const QByteArray &activation_token) {
    QJsonObject request{{"command", arguments.contains("--overlay") ? "overlay" : "show"}};
    for (qsizetype i = 0; i < arguments.size(); ++i) {
        const auto &option = arguments[i];
        if (option != "--launch-id" && option != "--scenario-id")
            continue;
        bool valid = false;
        const auto id = arguments.value(++i).toLongLong(&valid);
        if (!valid || id <= 0 || request.value("command") != "show")
            return std::nullopt;
        request.insert("command", option == "--launch-id" ? "launch" : "scenario");
        request.insert("id", QString::number(id));
    }
    // The activation token belongs to this invocation only.
    if (!activation_token.isEmpty() && activation_token.size() <= 4096 && !activation_token.contains('\0'))
        request.insert("activation_token", QString::fromUtf8(activation_token));
    return request;
}

QStringList foradeck::restart_arguments(const QStringList &arguments) {
    QStringList options;
    for (const auto &option : {QString("--background"), QString("--safe-mode")})
        if (arguments.contains(option))
            options.append(option);
    options.append("--wait-for-profile");
    return options;
}

foradeck::startup_delivery foradeck::forward_startup_request(const QString &server_name, const QJsonObject &request,
                                                             const int timeout_ms) {
    QDeadlineTimer deadline(timeout_ms);
    const auto remaining = [&] { return static_cast<int>(deadline.remainingTime()); };
    QLocalSocket socket;
    socket.setReadBufferSize(startup_acknowledgement_limit);
    while (remaining() > 0) {
        socket.connectToServer(server_name);
        if (socket.state() == QLocalSocket::ConnectedState || socket.waitForConnected(remaining()))
            break;
        socket.abort();
        // The first instance can own the profile lock before its channel is listening.
        if (const auto delay = std::min(remaining(), 40); delay > 0)
            QThread::msleep(delay);
    }
    if (socket.state() != QLocalSocket::ConnectedState)
        return startup_delivery::unconfirmed;
    const auto payload = QJsonDocument(request).toJson(QJsonDocument::Compact) + '\n';
    if (socket.write(payload) != payload.size())
        return startup_delivery::unconfirmed;
    while (socket.bytesToWrite() > 0 && remaining() > 0 && socket.waitForBytesWritten(remaining())) {
    }
    if (socket.bytesToWrite() > 0)
        return startup_delivery::unconfirmed;
    // Do not retry a written request: the owner may have queued it before losing the connection.
    while (!socket.canReadLine() && socket.bytesAvailable() < startup_acknowledgement_limit && remaining() > 0 &&
           socket.waitForReadyRead(remaining())) {
    }
    if (!socket.canReadLine())
        return startup_delivery::unconfirmed;
    const auto reply = socket.readLine(startup_acknowledgement_limit + 1);
    if (reply == "queued\n")
        return startup_delivery::queued;
    if (reply == "rejected\n")
        return startup_delivery::rejected;
    return startup_delivery::unconfirmed;
}

void foradeck::accept_startup_requests(QLocalServer &server, QObject &context,
                                       std::function<void(QJsonObject)> enqueue) {
    const auto accept = [&server, &context, enqueue = std::move(enqueue)] {
        while (auto *socket = server.nextPendingConnection()) {
            socket->setReadBufferSize(startup_request_limit + 1);
            const auto read = [socket, enqueue] {
                if (socket->state() != QLocalSocket::ConnectedState)
                    return;
                QJsonObject request;
                if (socket->bytesAvailable() <= startup_request_limit) {
                    if (socket->canReadLine())
                        request = QJsonDocument::fromJson(socket->readLine()).object();
                    else {
                        const auto legacy = socket->peek(socket->bytesAvailable());
                        if (legacy != "overlay" && legacy != "show")
                            return;
                        request.insert("command", QString::fromLatin1(socket->readAll()));
                    }
                }
                const auto valid = valid_startup_request(request);
                if (valid)
                    enqueue(std::move(request));
                socket->write(valid ? "queued\n" : "rejected\n");
                socket->disconnectFromServer();
            };
            QObject::connect(socket, &QLocalSocket::readyRead, &context, read);
            QObject::connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
            QTimer::singleShot(1500, socket, [socket] {
                socket->disconnectFromServer();
                socket->deleteLater();
            });
            read();
        }
    };
    QObject::connect(&server, &QLocalServer::newConnection, &context, accept);
    accept();
}
