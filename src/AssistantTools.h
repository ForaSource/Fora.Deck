#pragma once

#include <optional>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QStringList>

class QSettings;

namespace foradeck::ai {
inline constexpr auto disable_pending = "aiDisablePending";
enum class channel { mcp, cloud };

struct policy {
    bool enabled = false;
    bool automatic = false;
    QSet<QString> grants;
    bool allows(const QString &permission) const { return enabled && grants.contains(permission); }
    bool operator==(const policy &) const = default;
};

struct tool {
    QString name;
    QString purpose;
    QStringList permissions;
    QJsonObject schema;
    bool write = false;
    bool protected_action = false;
    QString collection{};
    QString operation{};
};

QString profile_identity(const QSettings &settings);
QString model_key(const QString &provider, const QString &model);
policy permissions(const QSettings &settings, channel origin);
const QList<tool> &tools();
const tool *find_tool(const QString &name);
bool available(const tool &entry, const policy &access);
QString validate(const tool &entry, const QJsonObject &args, const policy &access);
QJsonArray descriptors(const policy &access);
bool valid_identifier(const QString &value);
bool contains_secret(const QString &text);

struct proposal {
    QString name;
    QJsonObject arguments;
};

struct cloud_answer {
    QString text;
    QList<proposal> actions;
};

bool valid_model(const QString &model);
enum class payload_error { none, invalid, task_too_long, input_too_large, sensitive_input };
QJsonObject cloud_payload(const QString &provider, const QString &model, const QString &task,
                          const QJsonObject &context, const QStringList &actions, const policy &access,
                          payload_error *error = nullptr);
std::optional<cloud_answer> parse_answer(const QString &provider, const QByteArray &json, const QStringList &offered,
                                         const policy &access);
}
