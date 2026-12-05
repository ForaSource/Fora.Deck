#ifndef FORADECK_PLUGIN_PROTOCOL_H
#define FORADECK_PLUGIN_PROTOCOL_H

#include <QByteArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QtEndian>

namespace plugin_protocol {

inline constexpr qsizetype max_script_size = 1024 * 1024;
inline constexpr qsizetype max_request_size = 512 * 1024;
inline constexpr qsizetype max_frame_size = 2 * 1024 * 1024;
inline constexpr qsizetype header_size = sizeof(quint32);
inline constexpr int max_messages_per_second = 64;
inline constexpr qsizetype max_bytes_per_second = 4 * 1024 * 1024;
inline constexpr int sandbox_exit_code = 70;
inline constexpr int protocol_exit_code = 71;
inline constexpr int script_exit_code = 72;
inline constexpr unsigned long long memory_limit = 384ULL * 1024 * 1024;
inline constexpr unsigned long long cpu_seconds = 300;
#ifdef Q_OS_WIN
// Stable SID for Windows registryRead, required to initialize Qt Core's MPR dependency.
inline constexpr wchar_t runtime_registry_sid[] =
    L"S-1-15-3-1024-1065365936-1281604716-3511738428-1654721687-432734479-3232135806-4053264122-3456934681";
#endif

inline QByteArray frame_json(QByteArrayView json) {
    if (json.isEmpty() || json.size() > max_frame_size)
        return {};
    QByteArray frame(header_size, Qt::Uninitialized);
    qToBigEndian(static_cast<quint32>(json.size()), frame.data());
    frame.append(json.data(), json.size());
    return frame;
}

inline QByteArray frame_object(const QJsonObject &object) {
    return frame_json(QJsonDocument(object).toJson(QJsonDocument::Compact));
}

} // namespace plugin_protocol

#endif
