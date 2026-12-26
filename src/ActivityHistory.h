#ifndef FORADECK_ACTIVITY_HISTORY_H
#define FORADECK_ACTIVITY_HISTORY_H

#include <memory>

#include "Heartbeat.h"

// Independent from the memory-only charts and the catalog's own open counter.
class ActivityHistory final {
public:
    enum class mode { off, recording, paused };

    struct interval {
        qint64 begin_ms;
        qint64 end_ms;
        bool operator==(const interval &) const = default;
    };
    struct counts {
        qint64 starts = 0;
        qint64 last_start_ms = 0;
        bool operator==(const counts &) const = default;
    };

    ActivityHistory(const QString &settings_file, const QString &library_file);
    ~ActivityHistory();

    mode status() const;
    bool failed() const;
    bool in_use() const;
    bool library_available() const;
    quint64 revision() const;
    bool excluded(const QString &executable) const;
    counts observed(const QString &executable) const;
    const QVector<interval> &periods() const;

    bool set_mode(mode value);
    bool set_excluded(const QString &executable, bool exclude);
    bool clear();
    // Returns the executable identities in input order so the UI can group aliases.
    QStringList set_catalog(const QStringList &executables);
    void suspend();
    void append(const Heartbeat::system_sample &sample, qint64 timestamp_ms, qint64 elapsed_ms);

private:
    class State;
    std::unique_ptr<State> state;
};

#endif
