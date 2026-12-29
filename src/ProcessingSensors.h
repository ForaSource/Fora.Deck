#ifndef FORADECK_PROCESSING_SENSORS_H
#define FORADECK_PROCESSING_SENSORS_H

#include <memory>
#include <QStringList>

#include "Heartbeat.h"
#include "ProcessingBudget.h"

namespace processing_budget {

struct hardware {
    QString processor;
    QString architecture;
    QStringList instructions;
    int cores = -1;
    reading load;
};

// One on-demand snapshot for a worker thread. Adapter memory does not imply an available compute backend.
hardware inspect_hardware();

// Called serially by the existing system monitor pool. Only the current aggregate is published.
class Sampler {
    class Native;
    std::unique_ptr<Native> native;
    UsageHistory counters;
    QSet<quint32> tracked;
    struct snapshot {
        Heartbeat::system_sample totals;
        qint64 timestamp_ms = 0;
        qint64 monotonic_ms = 0;
        bool memory = false;
        bool cpu = false;
    };
    snapshot cached;
    struct io_counter {
        quint64 birth;
        quint64 bytes;
    };
    QHash<quint32, io_counter> previous;
    qint64 previous_ms = 0;
    qint64 previous_timestamp_ms = 0;

public:
    Sampler();
    ~Sampler();
    void observe(const Heartbeat::system_sample &live, qint64 timestamp_ms, qint64 monotonic_ms, bool memory, bool cpu);
    reading sample(QSet<quint32> children, bool memory, bool cpu, qint64 now);
};

}
#endif
