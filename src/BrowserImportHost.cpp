#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QThread>

#ifdef Q_OS_WIN
#include <windows.h>
#include <fcntl.h>

#include <io.h>
#else
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include "BrowserImportProtocol.h"

namespace {
int reply(const QByteArray &message) {
    const auto size = static_cast<std::uint32_t>(message.size());
    if (std::fwrite(&size, sizeof(size), 1, stdout) != 1 || std::fwrite(message.constData(), 1, size, stdout) != size ||
        std::fflush(stdout) != 0)
        return 1;
    return 0;
}

// A native message can stall partway through either its length prefix or its payload.
bool read_bytes(char *buffer, std::uint32_t count, const QDeadlineTimer &deadline) {
    while (count) {
        const auto remaining = deadline.remainingTime();
        if (remaining <= 0)
            return false;
#ifdef Q_OS_WIN
        const auto input = GetStdHandle(STD_INPUT_HANDLE);
        DWORD available = 0;
        if (!PeekNamedPipe(input, nullptr, 0, nullptr, &available, nullptr))
            return false;
        if (!available) {
            QThread::msleep(20);
            continue;
        }
        DWORD received = 0;
        if (!ReadFile(input, buffer, (std::min<DWORD>)(count, available), &received, nullptr) || !received)
            return false;
#else
        pollfd channel{STDIN_FILENO, POLLIN, 0};
        const auto ready = poll(&channel, 1, static_cast<int>(remaining));
        if (ready < 0 && errno == EINTR)
            continue;
        if (ready <= 0 || !(channel.revents & POLLIN))
            return false;
        const auto received = ::read(STDIN_FILENO, buffer, count);
        if (received < 0 && errno == EINTR)
            continue;
        if (received <= 0)
            return false;
#endif
        count -= static_cast<std::uint32_t>(received);
        buffer += received;
    }
    return true;
}

QByteArray read_message() {
    const QDeadlineTimer deadline(10000, Qt::PreciseTimer);
    std::uint32_t size = 0;
    if (!read_bytes(reinterpret_cast<char *>(&size), sizeof(size), deadline) || !size ||
        size > browser_import::message_limit)
        return {};
    QByteArray message(size, Qt::Uninitialized);
    return read_bytes(message.data(), size, deadline) ? message : QByteArray{};
}

bool browser_connected() {
#ifdef Q_OS_WIN
    return PeekNamedPipe(GetStdHandle(STD_INPUT_HANDLE), nullptr, 0, nullptr, nullptr, nullptr);
#else
    pollfd channel{STDIN_FILENO, 0, 0};
    return poll(&channel, 1, 0) >= 0 && channel.revents == 0;
#endif
}

bool same_user_server(const QLocalSocket &socket) {
#ifdef Q_OS_WIN
    ULONG process_id = 0;
    if (!GetNamedPipeServerProcessId(reinterpret_cast<HANDLE>(socket.socketDescriptor()), &process_id))
        return false;
    const auto close = [](void *handle) { CloseHandle(handle); };
    const std::unique_ptr<void, decltype(close)> process(
        OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process_id), close);
    HANDLE remote = nullptr;
    if (!process || !OpenProcessToken(process.get(), TOKEN_QUERY, &remote))
        return false;
    const std::unique_ptr<void, decltype(close)> remote_token(remote, close);
    HANDLE local = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &local))
        return false;
    const std::unique_ptr<void, decltype(close)> local_token(local, close);
    const auto user_info = [](const HANDLE token) {
        DWORD needed = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &needed);
        QByteArray data(needed, Qt::Uninitialized);
        return needed && GetTokenInformation(token, TokenUser, data.data(), needed, &needed) ? data : QByteArray{};
    };
    const auto remote_user = user_info(remote_token.get());
    const auto local_user = user_info(local_token.get());
    return !remote_user.isEmpty() && !local_user.isEmpty() &&
           EqualSid(reinterpret_cast<const TOKEN_USER *>(remote_user.constData())->User.Sid,
                    reinterpret_cast<const TOKEN_USER *>(local_user.constData())->User.Sid);
#else
    ucred peer{};
    socklen_t size = sizeof(peer);
    return getsockopt(static_cast<int>(socket.socketDescriptor()), SOL_SOCKET, SO_PEERCRED, &peer, &size) == 0 &&
           size == sizeof(peer) && peer.uid == geteuid();
#endif
}

bool send_line(QLocalSocket &socket, const QByteArray &message) {
    const QDeadlineTimer deadline(2000, Qt::PreciseTimer);
    const auto line = message + '\n';
    if (socket.write(line) != line.size())
        return false;
    while (socket.bytesToWrite()) {
        const auto remaining = deadline.remainingTime();
        if (remaining <= 0 || !socket.waitForBytesWritten(static_cast<int>(remaining)))
            return false;
    }
    return true;
}

int subscribe_capture(const QByteArray &hello, const QString &family) {
    while (browser_connected()) {
        QLocalSocket socket;
        socket.setReadBufferSize(1024);
        socket.connectToServer(browser_import::capture_server_name());
        if (socket.waitForConnected(500) && same_user_server(socket) && send_line(socket, hello)) {
            while (socket.state() == QLocalSocket::ConnectedState && browser_connected()) {
                if (!socket.canReadLine()) {
                    if (socket.bytesAvailable() >= 1024)
                        break;
                    socket.waitForReadyRead(650);
                    continue;
                }
                const auto request = socket.readLine().trimmed();
                const auto fields = QJsonDocument::fromJson(request).object();
                const auto code = fields.value("code").toString();
                if (fields.value("op") != "capture" || browser_import::server_name(code).isEmpty())
                    break;
                if (reply(request))
                    return 1;
                const auto message = read_message();
                if (message.isEmpty())
                    return 1;
                const auto snapshot = QJsonDocument::fromJson(message).object();
                const auto operation = snapshot.value("op");
                if ((operation != "capture_snapshot" && operation != "capture_error") ||
                    snapshot.value("version") != 1 || snapshot.value("browser").toString() != family ||
                    snapshot.value("code").toString() != code ||
                    !send_line(socket, QJsonDocument(snapshot).toJson(QJsonDocument::Compact)))
                    break;
            }
        }
        QThread::msleep(650);
    }
    return 0;
}
}

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
#ifdef Q_OS_WIN
    if (_setmode(_fileno(stdin), _O_BINARY) < 0 || _setmode(_fileno(stdout), _O_BINARY) < 0)
        return 1;
#endif
    const auto args = app.arguments();
    const auto chromium = args.value(1) == browser_import::chromium_origin;
    const auto firefox = args.value(2) == browser_import::firefox_id;
    if (!chromium && !firefox)
        return reply(R"({"status":"caller"})");

    const auto message = read_message();
    if (message.isEmpty())
        return reply(R"({"status":"size"})");
    const auto payload = QJsonDocument::fromJson(message).object();
    const auto endpoint = browser_import::server_name(payload.value("code").toString());
    const auto family = payload.value("browser").toString();
    if (firefox ? family != "firefox" : family != "chrome" && family != "edge")
        return reply(R"({"status":"invalid"})");
    const auto compact = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    if (payload.value("op") == "subscribe_capture" && payload.value("version") == 1)
        return subscribe_capture(compact, family);
    if (endpoint.isEmpty())
        return reply(R"({"status":"invalid"})");

    QLocalSocket socket;
    socket.setReadBufferSize(128);
    socket.connectToServer(endpoint);
    if (!socket.waitForConnected(2000))
        return reply(R"({"status":"no_request"})");
    if (!same_user_server(socket) || !send_line(socket, compact))
        return reply(R"({"status":"unavailable"})");
    const QDeadlineTimer deadline(3000, Qt::PreciseTimer);
    while (!socket.canReadLine() && socket.bytesAvailable() < 128) {
        const auto remaining = deadline.remainingTime();
        if (remaining <= 0 || !socket.waitForReadyRead(static_cast<int>(remaining)))
            break;
    }
    const auto response = socket.canReadLine() ? socket.readLine().trimmed() : QByteArray{};
    return reply(response.isEmpty() ? QByteArray(R"({"status":"unavailable"})") : response);
}
