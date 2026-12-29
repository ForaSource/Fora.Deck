#ifdef _WIN32
#include <windows.h>

#include <dxgi.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <wrl/client.h>
#endif

#include <algorithm>
#include <cmath>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QThread>
#include <utility>
#include <vector>

#include "ProcessingSensors.h"

namespace processing_budget {
#ifdef Q_OS_WIN
namespace {
bool valid(const PDH_FMT_COUNTERVALUE &entry) {
    return (entry.CStatus == PDH_CSTATUS_VALID_DATA || entry.CStatus == PDH_CSTATUS_NEW_DATA) &&
           std::isfinite(entry.doubleValue) && entry.doubleValue >= 0;
}

void instances(PDH_HCOUNTER counter, const auto &visit) {
    DWORD bytes = 0;
    DWORD count = 0;
    constexpr auto format = PDH_FMT_DOUBLE | PDH_FMT_NOCAP100 | PDH_FMT_NOSCALE;
    if (!counter ||
        PdhGetFormattedCounterArrayW(counter, format, &bytes, &count, nullptr) !=
            static_cast<PDH_STATUS>(PDH_MORE_DATA) ||
        !bytes || bytes > 16 * 1024 * 1024)
        return;
    constexpr auto size = sizeof(PDH_FMT_COUNTERVALUE_ITEM_W);
    std::vector<PDH_FMT_COUNTERVALUE_ITEM_W> data((bytes + size - 1) / size);
    if (PdhGetFormattedCounterArrayW(counter, format, &bytes, &count, data.data()) != ERROR_SUCCESS ||
        count > data.size())
        return;
    for (DWORD i = 0; i < count; ++i)
        if (data[i].szName && valid(data[i].FmtValue))
            visit(QString::fromWCharArray(data[i].szName), data[i].FmtValue.doubleValue);
}

struct adapter_info {
    QString name;
    qint64 bytes;
};

QHash<QString, adapter_info> adapters() {
    using Microsoft::WRL::ComPtr;
    QHash<QString, adapter_info> result;
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf()))))
        return result;
    for (UINT i = 0; i < 32; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        if (FAILED(factory->EnumAdapters1(i, adapter.GetAddressOf())))
            break;
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE))
            continue;
        const auto key = QStringLiteral("luid_0x%1_0x%2")
                             .arg(quint32(desc.AdapterLuid.HighPart), 8, 16, QLatin1Char('0'))
                             .arg(desc.AdapterLuid.LowPart, 8, 16, QLatin1Char('0'));
        result.insert(key, {QString::fromWCharArray(desc.Description), qint64(desc.DedicatedVideoMemory)});
    }
    return result;
}
}

class Sampler::Native {
    PDH_HQUERY query = nullptr;
    PDH_HCOUNTER idle = nullptr;
    PDH_HCOUNTER gpu = nullptr;
    PDH_HCOUNTER vram = nullptr;
    QHash<QString, adapter_info> devices;
    bool primed = false;

public:
    Native() {
        if (PdhOpenQueryW(nullptr, 0, &query) != ERROR_SUCCESS)
            return;
        const auto add = [this](const wchar_t *path, PDH_HCOUNTER &counter) {
            if (PdhAddEnglishCounterW(query, path, 0, &counter) != ERROR_SUCCESS)
                counter = nullptr;
        };
        add(L"\\PhysicalDisk(_Total)\\% Idle Time", idle);
        add(L"\\GPU Engine(*)\\Utilization Percentage", gpu);
        add(L"\\GPU Adapter Memory(*)\\Dedicated Usage", vram);
        if (gpu)
            devices = adapters();
    }

    ~Native() {
        if (query)
            PdhCloseQuery(query);
    }

    void collect(reading &load) {
        SYSTEM_POWER_STATUS status{};
        if (GetSystemPowerStatus(&status) && status.ACLineStatus <= 1)
            load.supply = status.ACLineStatus ? power::mains : power::battery;
        if (!query || PdhCollectQueryData(query) != ERROR_SUCCESS) {
            primed = false;
            return;
        }
        // Rate counters only have meaning after two consecutive successful collections.
        if (!std::exchange(primed, true))
            return;
        PDH_FMT_COUNTERVALUE disk{};
        if (idle && PdhGetFormattedCounterValue(idle, PDH_FMT_DOUBLE, nullptr, &disk) == ERROR_SUCCESS && valid(disk))
            load.io_pressure = std::clamp(100.0 - disk.doubleValue, 0.0, 100.0);

        // A GPU engine has one instance per process. Sum within that engine and report the busiest physical engine.
        static const QRegularExpression engine(R"(((luid_0x[0-9a-f]{8}_0x[0-9a-f]{8})_phys_\d+)_eng_\d+_)",
                                               QRegularExpression::CaseInsensitiveOption);
        QHash<QString, double> engines;
        QString physical;
        QString luid;
        instances(gpu, [&](const QString &name, double activity) {
            const auto instance = engine.match(name);
            if (!instance.hasMatch())
                return;
            auto &busy = engines[instance.captured().toLower()];
            busy = std::min(100.0, busy + activity);
            if (busy > load.gpu) {
                physical = instance.captured(1);
                luid = instance.captured(2).toLower();
                load.gpu = busy;
            }
        });
        if (luid.isEmpty())
            return;
        const auto device = devices.constFind(luid);
        load.adapter = device == devices.cend() ? physical : device->name;
        if (device == devices.cend() || device->bytes <= 0)
            return;
        load.total_vram = device->bytes;
        instances(vram, [&](const QString &name, double bytes) {
            if (name.compare(physical, Qt::CaseInsensitive) == 0 && bytes <= double(device->bytes))
                load.free_vram = device->bytes - static_cast<qint64>(bytes);
        });
    }
};
#else
namespace {
QByteArray read_value(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.read(4096).trimmed() : QByteArray{};
}

qint64 integer(const QString &path) {
    bool ok = false;
    const auto value = read_value(path).toLongLong(&ok);
    return ok ? value : -1;
}

power supply_state() {
    const QDir sources("/sys/class/power_supply");
    const auto names = sources.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
    auto state = power::unknown;
    for (const auto &entry : names) {
        const auto base = sources.filePath(entry + '/');
        if (read_value(base + "scope") == "Device")
            continue;
        const auto type = read_value(base + "type");
        if (type == "Mains" && integer(base + "online") == 1)
            state = power::mains;
        if (type == "Battery") {
            const auto status = read_value(base + "status");
            if (status == "Discharging")
                return power::battery;
            if (status == "Charging")
                state = power::mains;
        }
    }
    return state;
}
}

class Sampler::Native {
public:
    void collect(reading &load) {
        load.supply = supply_state();
        const auto psi = read_value("/proc/pressure/io");
        constexpr auto prefix = "some avg10=";
        if (psi.startsWith(prefix)) {
            bool ok = false;
            const auto value = psi.mid(qstrlen(prefix)).split(' ').value(0).toDouble(&ok);
            if (ok && value >= 0 && value <= 100)
                load.io_pressure = value;
        }
        const QDir devices("/sys/class/drm");
        static const QRegularExpression card("^card[0-9]+$");
        for (const auto &entry : devices.entryList({"card*"}, QDir::Dirs)) {
            if (!card.match(entry).hasMatch())
                continue;
            const auto base = devices.filePath(entry + "/device/");
            const auto busy = integer(base + "gpu_busy_percent");
            if (busy < 0 || busy > 100 || busy <= load.gpu)
                continue;
            load.gpu = double(busy);
            load.adapter = entry;
            const auto total = integer(base + "mem_info_vram_total");
            load.total_vram = total > 0 ? total : -1;
            const auto used = integer(base + "mem_info_vram_used");
            load.free_vram = used >= 0 && used <= load.total_vram ? load.total_vram - used : -1;
        }
    }
};
#endif

Sampler::Sampler() : tracked{static_cast<quint32>(QCoreApplication::applicationPid())} {
}
Sampler::~Sampler() = default;

void Sampler::observe(const Heartbeat::system_sample &live, qint64 timestamp_ms, qint64 monotonic_ms, bool memory,
                      bool cpu) {
    // Keep counters for our workers only. A processing request must never retain the live process list.
    cached = {{}, timestamp_ms, monotonic_ms, memory, cpu};
    auto &sample = cached.totals;
    sample.available = live.available;
    sample.cpu_seconds = live.cpu_seconds;
    sample.idle_seconds = live.idle_seconds;
    sample.total_memory_bytes = live.total_memory_bytes;
    sample.memory_bytes = live.memory_bytes;
    for (const auto &process : live.processes)
        if (tracked.contains(process.sample.pid) && process.sample.start_time)
            sample.processes.append({process.sample, {}, {}, 0});
}

reading Sampler::sample(QSet<quint32> children, bool memory, bool cpu, qint64 now) {
    children.insert(static_cast<quint32>(QCoreApplication::applicationPid()));
    children.remove(0);
    const auto wall = QDateTime::currentMSecsSinceEpoch();
    const auto elapsed = now - previous_ms;
    const bool continuous = UsageHistory::continuous(wall - previous_timestamp_ms, elapsed);
    if (!native || !continuous)
        native = std::make_unique<Native>();

    // Never use the same raw counter twice or average across a sleep, a metric change or a new worker.
    auto source = std::exchange(cached, {});
    constexpr auto fresh_ms = UsageHistory::stale_ms / 2;
    const bool same_workers = children == tracked;
    if (!source.totals.available || source.memory != memory || source.cpu != cpu || !same_workers ||
        source.monotonic_ms > now || now - source.monotonic_ms > fresh_ms || source.timestamp_ms > wall ||
        wall - source.timestamp_ms > fresh_ms)
        source = {Heartbeat::sample_indexing(children, memory, cpu), wall, now, memory, cpu};
    tracked = std::move(children);
    const auto &sample = source.totals;
    counters.append(sample, source.timestamp_ms, source.monotonic_ms);
    const auto &frame = counters.current();
    reading load;
    load.cpu = frame.cpu_percent;
    load.total_ram = frame.total_memory_bytes > 0 ? frame.total_memory_bytes : -1;
    if (frame.memory_bytes >= 0 && frame.memory_bytes <= load.total_ram)
        load.free_ram = load.total_ram - frame.memory_bytes;
    load.processors = std::max(1, QThread::idealThreadCount());
    if (frame.apps.size() == 1 && frame.process_count == tracked.size()) {
        if (same_workers)
            load.own_cpu = frame.apps.front().cpu_percent;
        load.own_ram = frame.apps.front().memory_bytes;
    }
    QHash<quint32, io_counter> current;
    double delta = 0;
    bool complete = continuous && same_workers;
    for (const auto &entry : sample.processes) {
        const auto pid = entry.sample.pid;
        const auto count = Heartbeat::process_io_bytes(entry.sample);
        if (!count)
            continue;
        current.insert(pid, {entry.sample.start_time, *count});
        const auto old = previous.constFind(pid);
        if (old == previous.cend() || old->birth != entry.sample.start_time || *count < old->bytes)
            complete = false;
        else
            delta += double(*count - old->bytes);
    }
    if (complete && current.size() == tracked.size())
        load.own_io_mib = delta * 1000.0 / (1024.0 * 1024.0 * double(elapsed));
    previous = std::move(current);
    previous_ms = now;
    previous_timestamp_ms = wall;
    native->collect(load);
    return load;
}
}
