#ifndef FORADECK_LAUNCH_ARGUMENTS_H
#define FORADECK_LAUNCH_ARGUMENTS_H

#include <functional>
#include <optional>
#include <QByteArray>
#include <QJsonObject>
#include <QStringList>
#include <string>
#include <string_view>
#include <vector>

class QLocalServer;
class QObject;

namespace foradeck {

// Разбирает пользовательские аргументы Linux без запуска оболочки и подстановок.
// Кавычки сохраняют пустые аргументы; обратная косая черта экранирует символы
// по правилам shell. NUL, незакрытые кавычки и конечный escape дают invalid_argument.
// Остальные байты (в том числе UTF-8) сохраняются без перекодирования.
std::vector<std::string> split_launch_arguments(std::string_view arguments);

std::optional<QJsonObject> startup_request(const QStringList &arguments, const QByteArray &activation_token = {});
QStringList restart_arguments(const QStringList &arguments);

enum class startup_delivery { queued, rejected, unconfirmed };
startup_delivery forward_startup_request(const QString &server_name, const QJsonObject &request, int timeout_ms = 5000);
void accept_startup_requests(QLocalServer &server, QObject &context, std::function<void(QJsonObject)> enqueue);

} // namespace foradeck

#endif // FORADECK_LAUNCH_ARGUMENTS_H
