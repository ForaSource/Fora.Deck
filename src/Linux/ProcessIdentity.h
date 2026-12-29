#ifndef FORADECK_LINUX_PROCESS_IDENTITY_H
#define FORADECK_LINUX_PROCESS_IDENTITY_H

#include <functional>
#include <QDir>

#include "Heartbeat.h"

namespace foradeck {

using process_file_reader = std::function<QByteArray(const QString &, qint64)>;

Heartbeat::process_snapshot sample_catalog_processes(const QVector<app_record> &applications, bool memory, bool cpu,
                                                     bool for_termination, const QDir &proc,
                                                     const process_file_reader &read_file);

} // namespace foradeck

#endif // FORADECK_LINUX_PROCESS_IDENTITY_H
