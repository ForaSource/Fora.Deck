#ifndef FORADECK_HEARTBEAT_H
#define FORADECK_HEARTBEAT_H

#include "CatalogTypes.h"

// Samples catalog processes and terminates applications after checking process identity.
class Heartbeat {
public:
    struct process_sample {
        quint32 pid = 0;
        quint64 start_time = 0;
        double cpu_seconds = -1;
        qint64 memory_bytes = -1;
    };
    using process_snapshot = QHash<QString, QVector<process_sample>>;
    static process_snapshot sample_processes(const QVector<app_record> &applications, bool memory, bool cpu);
    static void terminate_application(const app_record &application);
};

#ifdef _WIN32
namespace foradeck {
QString windows_process_path(quint32 process_id);
}
#endif

#endif //FORADECK_HEARTBEAT_H
