#ifndef FORADECK_PROCESSING_BUDGET_H
#define FORADECK_PROCESSING_BUDGET_H

#include <atomic>
#include <functional>
#include <memory>
#include <QElapsedTimer>
#include <QHash>
#include <QMutex>
#include <QSet>
#include <QString>

class QSettings;

namespace processing_budget {

enum class profile { automatic, economy, balanced, performance, custom };
enum class power { unknown, battery, mains };
enum class constraint {
    unknown,
    game,
    busy,
    battery,
    memory,
    graphics_memory,
    overload,
    recovering,
    normal,
    idle,
    boost
};

struct limits {
    int cpu = 10;
    int gpu = 15;
    int ram = 40;
    int vram = 40;
    int disk_mib = 32;
    bool operator==(const limits &) const = default;
};

struct preferences {
    profile mode = profile::automatic;
    limits custom;
    bool operator==(const preferences &) const = default;
};

preferences read_preferences(const QSettings &settings);

// Percentages cover the whole machine. Negative values mean the sensor could not provide a reading.
struct reading {
    double cpu = -1;
    double own_cpu = -1;
    double gpu = -1;
    double io_pressure = -1;
    double own_io_mib = -1;
    qint64 total_ram = -1;
    qint64 free_ram = -1;
    qint64 own_ram = -1;
    qint64 total_vram = -1;
    qint64 free_vram = -1;
    QString adapter;
    power supply = power::unknown;
    int processors = 1;
    bool idle = false;
};

struct allocation {
    limits target{3, 0, 40, 40, 8};
    constraint reason = constraint::unknown;
    int parallelism = 1;
    int duty = 15;
    int batch_percent = 25;
    bool suspended = false;
    bool release_sessions = false;
    bool operator==(const allocation &) const = default;
};

// The caller owns permission, quota and user pause decisions. A budget can only restrict authorized work.
class Governor {
    allocation active;
    int recovery_samples = 0;
    bool sampled = false;

public:
    const allocation &current() const { return active; }
    void update(const preferences &options, const reading &load, bool game, bool boost, bool gpu_engine,
                bool new_sample);
};

class Runtime {
    std::atomic<int> workers{1};
    std::atomic<int> duty{100};
    std::atomic<int> batch{100};
    std::atomic<qint64> foreground_until{0};
    mutable QMutex mutex;
    QHash<quint32, int> processes;
    friend class ChildProcess;
    friend int threads(int preferred);
    friend int io_batch(int maximum);
    friend bool ready(const std::function<bool()> &cancelled);

public:
    void apply(const allocation &value);
    void prioritize_search();
    QSet<quint32> children() const;
};

enum class activity { contents, names };

// A pool thread can also serve interactive queries. Never leak throttling beyond its current job.
class Scope {
    std::shared_ptr<Runtime> runtime;
    activity kind;
    Scope *previous = nullptr;
    QElapsedTimer working;
    friend class ChildProcess;
    friend int threads(int preferred);
    friend int io_batch(int maximum);
    friend bool ready(const std::function<bool()> &cancelled);

public:
    explicit Scope(std::shared_ptr<Runtime> runtime, activity kind = activity::contents);
    ~Scope();
    Scope(const Scope &) = delete;
    Scope &operator=(const Scope &) = delete;
};

class ChildProcess {
    std::shared_ptr<Runtime> runtime;
    quint32 pid = 0;

public:
    explicit ChildProcess(qint64 pid);
    ~ChildProcess();
    ChildProcess(const ChildProcess &) = delete;
    ChildProcess &operator=(const ChildProcess &) = delete;
};

int threads(int preferred);
int io_batch(int maximum);
bool ready(const std::function<bool()> &cancelled);

}
#endif
