#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <QHash>
#include <QSettings>
#include <QThread>
#include <utility>

#include "ProcessingBudget.h"

namespace processing_budget {
namespace {
thread_local Scope *scope = nullptr;

qint64 monotonic_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

bool percent(double value) {
    return std::isfinite(value) && value >= 0 && value <= 100;
}

limits ceiling(const preferences &options) {
    switch (options.mode) {
    case profile::economy:
        return {5, 0, 25, 0, 8};
    case profile::balanced:
        return {20, 25, 40, 40, 40};
    case profile::performance:
        return {70, 80, 60, 65, 160};
    case profile::custom:
        return options.custom;
    case profile::automatic:
        return {70, 80, 40, 40, 96};
    }
    return {};
}

}

preferences read_preferences(const QSettings &settings) {
    preferences value;
    const auto name = settings.value("content/load/profile").toString();
    if (name == "economy")
        value.mode = profile::economy;
    else if (name == "balanced")
        value.mode = profile::balanced;
    else if (name == "performance")
        value.mode = profile::performance;
    else if (name == "custom")
        value.mode = profile::custom;
    const auto read = [&](const QString &field, int fallback, int low, int high) {
        bool ok = false;
        const auto result = settings.value("content/load/" + field).toInt(&ok);
        return ok ? std::clamp(result, low, high) : fallback;
    };
    auto &user = value.custom;
    user.cpu = read("cpu", user.cpu, 1, 100);
    user.gpu = read("gpu", user.gpu, 0, 100);
    user.ram = read("ram", user.ram, 5, 90);
    user.vram = read("vram", user.vram, 0, 90);
    user.disk_mib = read("disk_mib", user.disk_mib, 1, 1024);
    return value;
}

void Governor::update(const preferences &options, const reading &load, bool game, bool boost, bool gpu_engine,
                      bool new_sample) {
    auto cap = ceiling(options);
    allocation next;
    const bool cpu_known = percent(load.cpu) && percent(load.own_cpu);
    const bool gpu_known = percent(load.gpu);
    const bool ram_known = load.total_ram > 0 && load.free_ram >= 0 && load.free_ram <= load.total_ram;
    const bool vram_known = load.total_vram > 0 && load.free_vram >= 0 && load.free_vram <= load.total_vram;
    const bool disk_known = percent(load.io_pressure);
    // Subtract our contribution before classifying external load. Own use still limits the duty cycle below.
    const auto external = cpu_known ? std::max(0.0, load.cpu - load.own_cpu) : load.cpu;
    const bool holding = active.suspended;
    const bool low_ram =
        ram_known && (load.free_ram < std::max<qint64>(256LL << 20, load.total_ram / (holding ? 10 : 20)) ||
                      (load.own_ram > 0 && load.own_ram > load.total_ram / 100 * cap.ram));
    const bool low_vram = vram_known && load.free_vram < load.total_vram / (holding ? 10 : 20);
    const bool overloaded = (percent(external) && external >= (holding ? 85 : 96)) ||
                            (disk_known && load.io_pressure >= (holding ? 85 : 98));
    const bool heavy_game = game || (gpu_known && load.gpu >= 90 && external >= 30);
    const bool busy = (percent(external) && external >= 70) || (gpu_known && load.gpu >= 75) ||
                      (disk_known && load.io_pressure >= 70);
    const bool uncertain = !cpu_known || !ram_known || !disk_known || load.supply == power::unknown;
    if (low_ram || (gpu_engine && low_vram) || overloaded) {
        next.suspended = true;
        next.reason = low_ram                  ? constraint::memory
                      : gpu_engine && low_vram ? constraint::graphics_memory
                                               : constraint::overload;
        cap.cpu = 1;
        cap.gpu = 0;
        cap.disk_mib = std::min(cap.disk_mib, 2);
    } else if (heavy_game) {
        next.reason = constraint::game;
        cap.cpu = 1;
        cap.gpu = 0;
        cap.disk_mib = std::min(cap.disk_mib, 2);
    } else if (load.supply == power::battery || uncertain || busy) {
        next.reason = load.supply == power::battery ? constraint::battery
                      : uncertain                   ? constraint::unknown
                                                    : constraint::busy;
        cap.cpu = std::min(cap.cpu, 3);
        cap.gpu = next.reason == constraint::busy ? std::min(cap.gpu, 5) : 0;
        cap.disk_mib = std::min(cap.disk_mib, 8);
    } else if (load.idle && external < 15 && load.io_pressure < 25 && gpu_known && load.gpu < 25) {
        next.reason = constraint::idle;
        cap.cpu = std::min(cap.cpu, 70);
        cap.gpu = std::min(cap.gpu, 80);
    } else {
        const bool faster = boost || options.mode == profile::performance;
        next.reason = !gpu_known ? constraint::unknown : boost ? constraint::boost : constraint::normal;
        cap.cpu = std::min(cap.cpu, faster && gpu_known ? 35 : 10);
        cap.gpu = std::min(cap.gpu, faster ? 40 : 15);
        cap.disk_mib = std::min(cap.disk_mib, faster && gpu_known ? 96 : 32);
    }
    // CPU-only executors must never imply GPU acceleration. Unknown accelerator capacity is not idle capacity.
    if (!gpu_engine || !gpu_known || !vram_known || cap.vram == 0 || low_vram)
        cap.gpu = 0;
    next.release_sessions = low_ram || (gpu_engine && low_vram);
    next.target = cap;
    const bool recovering = sampled && !next.suspended &&
                            (active.suspended || cap.cpu > active.target.cpu || cap.gpu > active.target.gpu ||
                             cap.disk_mib > active.target.disk_mib);
    if (recovering && !(boost && !active.suspended && next.reason == constraint::boost)) {
        if (new_sample)
            ++recovery_samples;
        if (recovery_samples < 3) {
            next.suspended = active.suspended;
            if (next.suspended || cap.cpu > active.target.cpu)
                next.reason = constraint::recovering;
            next.target.cpu = std::min(cap.cpu, active.target.cpu);
            next.target.gpu = std::min(cap.gpu, active.target.gpu);
            next.target.disk_mib = std::min(cap.disk_mib, active.target.disk_mib);
        } else {
            // Recover at most one step per stable interval; a single quiet sample should not cause a burst.
            next.target.cpu = std::min(cap.cpu, std::max(3, active.target.cpu * 2));
            next.target.gpu = std::min(cap.gpu, std::max(5, active.target.gpu * 2));
            next.target.disk_mib = std::min(cap.disk_mib, std::max(8, active.target.disk_mib * 2));
            recovery_samples = 0;
        }
    } else {
        recovery_samples = 0;
    }
    const auto capacity = next.target.cpu * std::clamp(load.processors, 1, 1024);
    next.parallelism = std::clamp(capacity / 100, 1, 4);
    next.duty = std::clamp(capacity / next.parallelism, 1, 100);
    if (percent(load.own_cpu) && load.own_cpu > next.target.cpu)
        next.duty = std::clamp(int(100.0 * next.target.cpu / load.own_cpu), 1, next.duty);
    if (std::isfinite(load.own_io_mib) && load.own_io_mib > next.target.disk_mib)
        next.duty = std::clamp(int(100.0 * next.target.disk_mib / load.own_io_mib), 1, next.duty);
    next.batch_percent = std::clamp(std::min(next.target.disk_mib * 3, next.duty), 6, 100);
    sampled |= new_sample;
    active = next;
}

void Runtime::apply(const allocation &value) {
    workers.store(value.parallelism);
    duty.store(value.duty);
    batch.store(value.batch_percent);
}

void Runtime::prioritize_search() {
    foreground_until.store(monotonic_ms() + 250);
}

QSet<quint32> Runtime::children() const {
    const QMutexLocker lock(&mutex);
    return {processes.keyBegin(), processes.keyEnd()};
}

Scope::Scope(std::shared_ptr<Runtime> runtime, activity kind)
    : runtime(std::move(runtime)), kind(kind), previous(std::exchange(scope, this)) {
    working.start();
}

Scope::~Scope() {
    scope = previous;
}

ChildProcess::ChildProcess(qint64 id) {
    if (!scope || !scope->runtime || id <= 0 || id > std::numeric_limits<quint32>::max())
        return;
    runtime = scope->runtime;
    pid = static_cast<quint32>(id);
    const QMutexLocker lock(&runtime->mutex);
    ++runtime->processes[pid];
}

ChildProcess::~ChildProcess() {
    if (!runtime)
        return;
    const QMutexLocker lock(&runtime->mutex);
    if (--runtime->processes[pid] == 0)
        runtime->processes.remove(pid);
}

int threads(const int preferred) {
    return scope && scope->runtime ? std::clamp(scope->runtime->workers.load(), 1, std::max(1, preferred)) : preferred;
}

int io_batch(int maximum) {
    if (!scope || !scope->runtime || maximum <= 0)
        return maximum;
    return std::max({1, maximum / 16, static_cast<int>(qint64(maximum) * scope->runtime->batch.load() / 100)});
}

bool ready(const std::function<bool()> &cancelled) {
    const auto stopped = [&] { return cancelled && cancelled(); };
    if (!scope || !scope->runtime)
        return !stopped();
    auto &budget = *scope->runtime;
    const auto work = scope->working.elapsed();
    // A stream of queries may defer the next batch, but must not keep extending this wait.
    const auto foreground = budget.foreground_until.load();
    if (work < 8 && foreground <= monotonic_ms())
        return !stopped();
    const auto duty = std::clamp(budget.duty.load(), 1, 100);
    const auto delay = std::min<qint64>(scope->kind == activity::names ? 4 : 8000, work * (100 - duty) / duty);
    auto deadline = monotonic_ms() + delay;
    if (scope->kind == activity::contents)
        deadline = std::max(deadline, foreground);
    while (!stopped()) {
        const auto now = monotonic_ms();
        if (now >= deadline) {
            scope->working.restart();
            return true;
        }
        QThread::msleep(static_cast<unsigned long>(std::min<qint64>(25, deadline - now)));
    }
    return false;
}
}
