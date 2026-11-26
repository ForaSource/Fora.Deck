#include <cstdint>
#include <cstdio>
#include <QCoreApplication>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>

#ifdef Q_OS_WIN
#include <fcntl.h>

#include <io.h>
#endif

#include "browser_import_protocol.h"

namespace {
int reply(const QByteArray &message) {
    const auto size = static_cast<std::uint32_t>(message.size());
    if (std::fwrite(&size, sizeof(size), 1, stdout) != 1 || std::fwrite(message.constData(), 1, size, stdout) != size ||
        std::fflush(stdout) != 0)
        return 1;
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

    std::uint32_t size = 0;
    if (std::fread(&size, sizeof(size), 1, stdin) != 1 || !size || size > browser_import::message_limit)
        return reply(R"({"status":"size"})");
    QByteArray message(size, Qt::Uninitialized);
    if (std::fread(message.data(), 1, size, stdin) != size)
        return reply(R"({"status":"invalid"})");
    const auto payload = QJsonDocument::fromJson(message).object();
    const auto endpoint = browser_import::server_name(payload.value("code").toString());
    const auto family = payload.value("browser").toString();
    if (endpoint.isEmpty() || (firefox ? family != "firefox" : family != "chrome" && family != "edge"))
        return reply(R"({"status":"invalid"})");

    QLocalSocket socket;
    socket.connectToServer(endpoint);
    if (!socket.waitForConnected(2000))
        return reply(R"({"status":"no_request"})");
    message = QJsonDocument(payload).toJson(QJsonDocument::Compact) + '\n';
    if (socket.write(message) != message.size())
        return reply(R"({"status":"unavailable"})");
    while (socket.bytesToWrite() && socket.waitForBytesWritten(2000)) {
    }
    socket.setReadBufferSize(128);
    while (!socket.canReadLine() && socket.bytesAvailable() < 128 && socket.waitForReadyRead(3000)) {
    }
    const auto response = socket.readLine().trimmed();
    return reply(response.isEmpty() ? QByteArray(R"({"status":"unavailable"})") : response);
}
