#include <cmath>
#include <limits>

#include "Heartbeat.h"
#include "PathHelpers.h"

namespace {
double package_watts(const Heartbeat::package_energy &previous, const Heartbeat::package_energy &current,
                     qint64 elapsed_ms) {
    if (previous.isEmpty() || current.size() != previous.size() || elapsed_ms <= 0)
        return -1;
    double total = 0;
    for (auto it = current.cbegin(); it != current.cend(); ++it) {
        const auto old = previous.constFind(it.key());
        if (old == previous.cend() || it->joules < old->joules)
            return -1;
        double seconds = elapsed_ms / 1000.0;
        // EMI timestamps the energy reading itself. Other meters use the sampler's monotonic clock.
        if (it->time_100ns || old->time_100ns) {
            if (!old->time_100ns || it->time_100ns <= old->time_100ns)
                return -1;
            seconds = (it->time_100ns - old->time_100ns) / 10000000.0;
        }
        total += (it->joules - old->joules) / seconds;
    }
    return std::isfinite(total) ? total : -1;
}

qsizetype frame_storage(const UsageHistory::frame &frame) {
    // Include spare vector capacity, strings and a margin for container and allocation overhead.
    qsizetype bytes = 512 + sizeof(frame) + frame.apps.capacity() * sizeof(UsageHistory::application_load);
    for (const auto &app : frame.apps)
        bytes += 128 + app.name.capacity() * sizeof(QChar) + app.members.capacity() * sizeof(UsageHistory::instance);
    for (const auto &event : frame.launches)
        bytes += 64 + event.capacity() * sizeof(QChar);
    return bytes;
}
}

bool UsageHistory::continuous(qint64 wall_delta, qint64 elapsed) {
    return wall_delta > 0 && wall_delta <= stale_ms && elapsed > 0 && elapsed <= stale_ms &&
           std::abs(wall_delta - elapsed) <= interval_ms;
}

bool UsageHistory::valid_retention(int duration) {
    return duration == 0 || duration == 5 || duration == 15 || duration == 60;
}

bool UsageHistory::set_retention(const int duration) {
    if (!valid_retention(duration))
        return false;
    minutes = duration;
    trim();
    return true;
}

void UsageHistory::disable_metrics(bool memory, bool cpu) {
    if (!memory && !cpu)
        return;
    if (cpu) {
        previous.clear();
        previous_packages.clear();
        previous_cpu = -1;
        previous_idle = -1;
    }
    const auto remove = [memory, cpu](frame &entry) {
        if (cpu) {
            entry.cpu_percent = -1;
            entry.cpu_watts = -1;
        }
        if (memory) {
            entry.memory_bytes = -1;
            entry.total_memory_bytes = -1;
        }
        for (auto &app : entry.apps) {
            if (cpu)
                app.cpu_percent = -1;
            if (memory)
                app.memory_bytes = -1;
        }
    };
    remove(latest);
    for (auto &entry : history)
        remove(entry);
}

void UsageHistory::trim() {
    while (!history.empty() && (!minutes || history.size() > max_samples || retained_bytes > max_bytes ||
                                latest.timestamp_ms - history.front().timestamp_ms >= minutes * 60000)) {
        retained_bytes -= history.front().storage_bytes;
        history.pop_front();
    }
}

void UsageHistory::append(const Heartbeat::system_sample &sample, const qint64 timestamp_ms, const qint64 monotonic_ms,
                          const QStringList &launches) {
    const auto wall_delta = timestamp_ms - latest.timestamp_ms;
    const auto elapsed = monotonic_ms - previous_ms;
    if (wall_delta < 0 || elapsed < 0) {
        history.clear();
        retained_bytes = 0;
    }

    frame next;
    next.available = sample.available;
    next.timestamp_ms = timestamp_ms;
    next.launches = launches;
    next.gap = !sample.available || (latest.timestamp_ms && (!latest.available || !continuous(wall_delta, elapsed)));
    next.memory_bytes = sample.memory_bytes;
    next.total_memory_bytes = sample.total_memory_bytes;
    if (!next.gap)
        next.cpu_watts = package_watts(previous_packages, sample.packages, elapsed);
    previous_packages = sample.packages;
    // System CPU time already includes all logical processors, including idle time.
    const auto capacity = sample.cpu_seconds - previous_cpu;
    const auto idle = sample.idle_seconds - previous_idle;
    const bool cpu_valid = !next.gap && previous_cpu >= 0 && capacity > 0 && std::isfinite(capacity);
    if (cpu_valid && previous_idle >= 0 && idle >= 0 && idle <= capacity)
        next.cpu_percent = 100.0 * (capacity - idle) / capacity;

    QHash<QString, qsizetype> groups;
    QHash<quint32, counter> counters;
    counters.reserve(sample.processes.size());
    for (const auto &process : sample.processes) {
        const auto &reading = process.sample;
        if (!reading.pid || counters.contains(reading.pid))
            continue;
        // Never merge an unverified service with a user application just because the filenames match.
        const auto key =
            process.executable.isEmpty() ? "unverified:" + process.name : normalized_path(process.executable);
        auto group = groups.constFind(key);
        if (group == groups.cend()) {
            group = groups.insert(key, next.apps.size());
            auto &app = next.apps.emplaceBack();
            app.name = process.name.left(128);
            app.executable_hash = qHash(key);
            app.cpu_percent = 0;
            app.memory_bytes = 0;
        }
        auto &app = next.apps[*group];
        app.members.append({reading.pid, reading.start_time});
        const auto hash = app.executable_hash;
        const auto old = previous.constFind(reading.pid);
        const auto delta = old == previous.cend() ? -1 : reading.cpu_seconds - old->seconds;
        if (!cpu_valid || !reading.start_time || old == previous.cend() || old->start_time != reading.start_time ||
            old->executable_hash != hash || old->seconds < 0 || delta < 0 || !std::isfinite(delta))
            app.cpu_percent = -1;
        else if (app.cpu_percent >= 0)
            app.cpu_percent = qMin(100.0, app.cpu_percent + 100.0 * delta / capacity);
        if (app.memory_bytes < 0 || reading.memory_bytes < 0 ||
            reading.memory_bytes > std::numeric_limits<qint64>::max() - app.memory_bytes)
            app.memory_bytes = -1;
        else
            app.memory_bytes += reading.memory_bytes;
        counters.insert(reading.pid, {reading.start_time, reading.cpu_seconds, hash});
    }
    next.process_count = counters.size();
    previous = std::move(counters);
    previous_cpu = sample.cpu_seconds;
    previous_idle = sample.idle_seconds;
    previous_ms = monotonic_ms;
    latest = std::move(next);
    if (minutes) {
        latest.storage_bytes = frame_storage(latest);
        retained_bytes += latest.storage_bytes;
        history.push_back(latest);
        trim();
    }
}
