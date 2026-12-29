#ifndef FORADECK_HEARTBEAT_H
#define FORADECK_HEARTBEAT_H

#include <deque>
#include <optional>

#include "CatalogTypes.h"

// Catalog matching and whole-system sampling have different identity and privacy requirements.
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

    struct system_process {
        process_sample sample;
        QString name;
        QString executable;
        quint32 parent_pid = 0;
    };
    struct energy_counter {
        double joules;
        quint64 time_100ns = 0;
    };
    using package_energy = QHash<QString, energy_counter>;
    struct system_sample {
        bool available = false;
        double cpu_seconds = -1;
        double idle_seconds = -1;
        qint64 memory_bytes = -1;
        qint64 total_memory_bytes = -1;
        QVector<system_process> processes;
        package_energy packages;
        // Timestamp immediately before enumeration, in process_sample::start_time units.
        quint64 birth_cutoff = 0;
    };
    static system_sample sample_system(bool memory, bool cpu);
    // Machine totals plus explicitly tracked indexing workers. No process enumeration or package energy reads.
    static system_sample sample_indexing(const QSet<quint32> &pids, bool memory, bool cpu);
    static std::optional<quint64> process_io_bytes(const process_sample &expected);
    static bool can_control(quint32 pid, quint64 start_time, const QString &executable);
    static bool terminate_one(quint32 pid, quint64 start_time, const QString &executable);
};

class UsageHistory {
public:
    struct instance {
        quint32 pid;
        quint64 start_time;
    };
    struct application_load {
        QString name;
        QVector<instance> members;
        double cpu_percent = -1;
        qint64 memory_bytes = -1;
        size_t executable_hash = 0;
    };
    struct frame {
        bool available = false;
        bool gap = false;
        qint64 timestamp_ms = 0;
        double cpu_percent = -1;
        double cpu_watts = -1;
        qint64 memory_bytes = -1;
        qint64 total_memory_bytes = -1;
        qsizetype process_count = 0;
        QVector<application_load> apps;
        QStringList launches;
        qsizetype storage_bytes = 0;
    };

    static constexpr int interval_ms = 2500;
    static constexpr int stale_ms = 3 * interval_ms;
    static constexpr qsizetype max_bytes = 64 * 1024 * 1024;
    static constexpr size_t max_samples = 3600 * 1000 / interval_ms;

    static bool continuous(qint64 wall_delta, qint64 elapsed);
    static bool valid_retention(int minutes);
    bool set_retention(int minutes);
    void disable_metrics(bool memory, bool cpu);
    int retention() const { return minutes; }
    void append(const Heartbeat::system_sample &sample, qint64 timestamp_ms, qint64 monotonic_ms,
                const QStringList &launches = {});
    const frame &current() const { return latest; }
    const auto &frames() const { return history; }
    qsizetype storage_bytes() const { return retained_bytes; }

private:
    struct counter {
        quint64 start_time;
        double seconds;
        size_t executable_hash;
    };
    int minutes = 0;
    qsizetype retained_bytes = 0;
    qint64 previous_ms = 0;
    double previous_cpu = -1;
    double previous_idle = -1;
    Heartbeat::package_energy previous_packages;
    QHash<quint32, counter> previous;
    frame latest;
    std::deque<frame> history;
    void trim();
};

#ifdef _WIN32
namespace foradeck {
QString windows_process_path(quint32 process_id);
}
#endif

#endif //FORADECK_HEARTBEAT_H
