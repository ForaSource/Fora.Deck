#include <windows.h>
#include <tlhelp32.h>

#include <bit>
#include <cfgmgr32.h>
#include <cwchar>
#include <iterator>
#include <limits>
#include <memory>
#include <psapi.h>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QtEndian>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <winioctl.h>

#include "Application.h"
#include "Heartbeat.h"
#include "PathHelpers.h"
#include "ProcessIdentity.h"

namespace {
using unique_handle = std::unique_ptr<void, decltype(&CloseHandle)>;

// MinGW does not ship emi.h. Read the EMI wire format by offset because V2 channel
// records are variable-length and the next channel need not be DWORD-aligned.
bool read_meter(HANDLE meter, DWORD function, void *output, DWORD size) {
    DWORD received = 0;
    return DeviceIoControl(meter, CTL_CODE(FILE_DEVICE_UNKNOWN, function, METHOD_BUFFERED, FILE_READ_ACCESS), nullptr,
                           0, output, size, &received, nullptr) &&
           received == size;
}

void read_packages(HANDLE meter, const QString &device, Heartbeat::package_energy &result) {
    USHORT version = 0;
    DWORD size = 0;
    if (!read_meter(meter, 0, &version, sizeof(version)) || (version != 1 && version != 2) ||
        !read_meter(meter, 1, &size, sizeof(size)) || size < 72 || size > 65536)
        return;
    QByteArray metadata(size, Qt::Uninitialized);
    if (!read_meter(meter, 2, metadata.data(), size))
        return;
    const auto *data = metadata.constData();
    // Both headers contain two WCHAR[16] strings and a USHORT hardware revision.
    // V1 starts with the unit and ends with a name. V2 ends with a count and a channel array.
    const int count = version == 1 ? 1 : qFromLittleEndian<quint16>(data + 66);
    if (!count || count > 1024)
        return;
    struct measurement {
        quint64 energy;
        quint64 time;
    };
    QVector<measurement> values(count);
    if (!read_meter(meter, 3, values.data(), static_cast<DWORD>(count * sizeof(measurement))))
        return;
    static const QRegularExpression package(QStringLiteral("^RAPL_Package[0-9]+_PKG$"));
    qsizetype offset = 68;
    for (int i = 0; i < count; ++i) {
        if (version == 2 && offset + 6 > metadata.size())
            return;
        const auto unit = qFromLittleEndian<quint32>(data + (version == 1 ? 0 : offset));
        const auto bytes = qFromLittleEndian<quint16>(data + (version == 1 ? 70 : offset + 4));
        offset = version == 1 ? 72 : offset + 6;
        if (bytes % 2 || offset + bytes > metadata.size())
            return;
        const auto name =
            QString::fromUtf16(reinterpret_cast<const char16_t *>(data + offset), bytes / 2).section(QChar::Null, 0, 0);
        offset += bytes;
        // Unit 0 is picowatt-hours. Exclude individual cores, integrated graphics and DRAM.
        if (unit == 0 && (package.match(name).hasMatch() || name == "Current Socket Energy"))
            result.insert(device + '/' + name, {values[i].energy * 3.6e-9, values[i].time});
    }
}

Heartbeat::package_energy package_counters() {
    GUID energy_meter{0x45bd8344, 0x7ed6, 0x49cf, {0xa4, 0x40, 0xc2, 0x76, 0xc9, 0x33, 0xb0, 0x53}};
    Heartbeat::package_energy result;
    ULONG length = 0;
    if (CM_Get_Device_Interface_List_SizeW(&length, &energy_meter, nullptr, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) !=
            CR_SUCCESS ||
        length < 2 || length > 1024 * 1024)
        return {};
    QVector<wchar_t> paths(length);
    if (CM_Get_Device_Interface_ListW(&energy_meter, nullptr, paths.data(), length,
                                      CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS)
        return {};
    for (const auto *path = paths.constData(); *path; path += std::wcslen(path) + 1) {
        const auto raw =
            CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (raw != INVALID_HANDLE_VALUE) {
            const unique_handle meter(raw, &CloseHandle);
            read_packages(meter.get(), QString::fromWCharArray(path), result);
        }
    }
    return result;
}

quint64 ticks(const FILETIME &time) {
    return (quint64(time.dwHighDateTime) << 32) | time.dwLowDateTime;
}

Heartbeat::process_sample read_sample(HANDLE process, DWORD pid, bool memory, bool cpu) {
    Heartbeat::process_sample sample;
    sample.pid = pid;
    FILETIME created{}, exited{}, kernel{}, user{};
    if (GetProcessTimes(process, &created, &exited, &kernel, &user)) {
        sample.start_time = ticks(created);
        if (cpu)
            sample.cpu_seconds = (double(ticks(kernel)) + double(ticks(user))) / 10000000.0;
    }
    if (memory) {
        PROCESS_MEMORY_COUNTERS counters{};
        counters.cb = sizeof(counters);
        if (K32GetProcessMemoryInfo(process, &counters, sizeof(counters)))
            sample.memory_bytes = static_cast<qint64>(counters.WorkingSetSize);
    }
    return sample;
}

QString process_path(HANDLE process) {
    wchar_t path[32768];
    DWORD length = static_cast<DWORD>(std::size(path));
    return QueryFullProcessImageNameW(process, 0, path, &length) ? QString::fromWCharArray(path, length) : QString{};
}

template <typename Visitor> bool visit_processes(Visitor visitor) {
    const auto raw_snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (raw_snapshot == INVALID_HANDLE_VALUE)
        return false;
    const unique_handle snapshot(raw_snapshot, &CloseHandle);
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (!Process32FirstW(snapshot.get(), &entry))
        return false;
    do {
        if (entry.th32ProcessID)
            visitor(entry.th32ProcessID, QString::fromWCharArray(entry.szExeFile), entry.th32ParentProcessID);
    } while (Process32NextW(snapshot.get(), &entry));
    return GetLastError() == ERROR_NO_MORE_FILES;
}

std::pair<bool, DWORD> check_process_handle(const HANDLE process_handle, const std::wstring &expected_path) {
    const auto wait_result = WaitForSingleObject(process_handle, 0);
    if (wait_result == WAIT_OBJECT_0) {
        return {false, 0};
    }
    if (wait_result == WAIT_FAILED) {
        return {false, GetLastError()};
    }

    wchar_t process_path[32768]{};
    DWORD path_length = static_cast<DWORD>(std::size(process_path));
    if (!QueryFullProcessImageNameW(process_handle, 0, process_path, &path_length)) {
        const auto error_code = GetLastError();
        if (WaitForSingleObject(process_handle, 0) == WAIT_OBJECT_0) {
            return {false, 0};
        }
        return {false, error_code};
    }

    const int comparison = CompareStringOrdinal(process_path, -1, expected_path.c_str(), -1, TRUE);
    if (comparison == 0) {
        return {false, GetLastError()};
    }
    // The process may have exited while its path was being read.
    const auto final_wait = WaitForSingleObject(process_handle, 0);
    if (final_wait == WAIT_FAILED) {
        return {false, GetLastError()};
    }
    return {comparison == CSTR_EQUAL && final_wait == WAIT_TIMEOUT, 0};
}

bool logon_session(HANDLE process, LUID &session) {
    HANDLE raw = nullptr;
    if (!OpenProcessToken(process, TOKEN_QUERY, &raw))
        return false;
    const unique_handle token(raw, &CloseHandle);
    TOKEN_STATISTICS stats{};
    DWORD needed = 0;
    if (!GetTokenInformation(token.get(), TokenStatistics, &stats, sizeof(stats), &needed))
        return false;
    session = stats.AuthenticationId;
    return true;
}

unique_handle verified_target(DWORD pid, quint64 start_time, const QString &executable, DWORD access) {
    unique_handle target(nullptr, &CloseHandle);
    if (!pid || !start_time || executable.isEmpty())
        return target;
    target.reset(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE | access, FALSE, pid));
    using critical_query = BOOL(WINAPI *)(HANDLE, PBOOL);
    static const auto critical =
        std::bit_cast<critical_query>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "IsProcessCritical"));
    BOOL system = TRUE;
    LUID ours{}, other{};
    DWORD session = 0, current_session = 0, shell_pid = 0;
    const auto self = GetCurrentProcessId();
    const auto shell = GetShellWindow();
    if (!target || (shell && !GetWindowThreadProcessId(shell, &shell_pid)) || !critical ||
        !critical(target.get(), &system) || !ProcessIdToSessionId(pid, &session) ||
        !ProcessIdToSessionId(self, &current_session) || !logon_session(GetCurrentProcess(), ours) ||
        !logon_session(target.get(), other)) {
        target.reset();
        return target;
    }
    const foradeck::windows_process_identity identity{pid,
                                                      self,
                                                      shell_pid,
                                                      session,
                                                      current_session,
                                                      ours.HighPart == other.HighPart && ours.LowPart == other.LowPart,
                                                      system != FALSE};
    if (!identity.controllable() || read_sample(target.get(), pid, false, false).start_time != start_time ||
        !check_process_handle(target.get(), QDir::toNativeSeparators(executable).toStdWString()).first)
        target.reset();
    return target;
}
}

QString foradeck::windows_process_path(const quint32 process_id) {
    const unique_handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process_id), &CloseHandle);
    return process ? process_path(process.get()) : QString{};
}

Heartbeat::process_snapshot Heartbeat::sample_processes(const QVector<app_record> &applications, const bool memory,
                                                        const bool cpu) {
    QSet<QString> names;
    QSet<QString> expected_paths;
    process_snapshot paths;
    for (const auto &application : applications) {
        const auto path = Application::process_path(application);
        if (path.isEmpty())
            continue;
        names.insert(QFileInfo(path).fileName().toCaseFolded());
        expected_paths.insert(normalized_path(path));
    }
    if (names.isEmpty()) {
        return paths;
    }
    const bool success = visit_processes([&](DWORD pid, const QString &name, DWORD) {
        if (!names.contains(name.toCaseFolded()))
            return;
        const unique_handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, pid),
                                    &CloseHandle);
        if (!process)
            return;
        const auto path = process_path(process.get());
        if (path.isEmpty() || WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT)
            return;
        const auto key = normalized_path(path);
        if (expected_paths.contains(key))
            paths[key].append(read_sample(process.get(), pid, memory, cpu));
    });
    if (!success) {
        throw std::runtime_error(
            QCoreApplication::translate("Fora.Deck", "Could not retrieve the Windows process list.").toStdString());
    }
    return paths;
}

namespace {
void machine_totals(Heartbeat::system_sample &result, const bool memory, const bool cpu) {
    FILETIME idle{}, kernel{}, user{};
    if (cpu && GetActiveProcessorGroupCount() > 1) {
        // GetSystemTimes covers only the calling thread's primary group on these machines.
        // Use the full machine capacity for process deltas and leave global utilization unknown.
        const auto count = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
        if (count)
            result.cpu_seconds = double(GetTickCount64()) * count / 1000.0;
    } else if (cpu && GetSystemTimes(&idle, &kernel, &user)) {
        // Windows already includes idle time in kernel time.
        result.cpu_seconds = (double(ticks(kernel)) + double(ticks(user))) / 10000000.0;
        result.idle_seconds = double(ticks(idle)) / 10000000.0;
    }
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    if (memory && GlobalMemoryStatusEx(&status) && status.ullTotalPhys >= status.ullAvailPhys) {
        result.total_memory_bytes = static_cast<qint64>(status.ullTotalPhys);
        result.memory_bytes = static_cast<qint64>(status.ullTotalPhys - status.ullAvailPhys);
    }
}
}

Heartbeat::system_sample Heartbeat::sample_indexing(const QSet<quint32> &pids, const bool memory, const bool cpu) {
    system_sample result;
    machine_totals(result, memory, cpu);
    for (const auto pid : pids) {
        const unique_handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid), &CloseHandle);
        if (!process)
            continue;
        const auto reading = read_sample(process.get(), pid, memory, cpu);
        if (reading.start_time)
            result.processes.append({reading, {}, {}, 0});
    }
    result.available = !result.processes.isEmpty();
    return result;
}

std::optional<quint64> Heartbeat::process_io_bytes(const process_sample &expected) {
    const unique_handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, expected.pid), &CloseHandle);
    IO_COUNTERS io{};
    if (!expected.start_time || !process ||
        read_sample(process.get(), expected.pid, false, false).start_time != expected.start_time ||
        !GetProcessIoCounters(process.get(), &io) ||
        io.ReadTransferCount > std::numeric_limits<quint64>::max() - io.WriteTransferCount)
        return {};
    return io.ReadTransferCount + io.WriteTransferCount;
}

Heartbeat::system_sample Heartbeat::sample_system(const bool memory, const bool cpu) {
    system_sample result;
    if (cpu)
        result.packages = package_counters();
    machine_totals(result, memory, cpu);
    FILETIME before{};
    GetSystemTimeAsFileTime(&before);
    result.birth_cutoff = ticks(before);
    result.available = visit_processes([&](DWORD pid, const QString &name, DWORD parent_pid) {
        const unique_handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid), &CloseHandle);
        if (!process) {
            result.processes.append({{pid}, name, {}, parent_pid});
            return;
        }
        const auto path = process_path(process.get());
        result.processes.append({read_sample(process.get(), pid, memory, cpu),
                                 path.isEmpty() ? name : QFileInfo(path).fileName(), path, parent_pid});
    });
    if (!result.available)
        return {};
    return result;
}

bool Heartbeat::can_control(quint32 pid, quint64 start_time, const QString &executable) {
    return bool(verified_target(pid, start_time, executable, 0));
}

bool Heartbeat::terminate_one(quint32 pid, quint64 start_time, const QString &executable) {
    const auto process = verified_target(pid, start_time, executable, PROCESS_TERMINATE);
    return process && TerminateProcess(process.get(), 1);
}

void Heartbeat::terminate_application(const app_record &application) {
    const auto processes = sample_processes({application}, false, false);
    QStringList errors;
    for (auto it = processes.cbegin(); it != processes.cend(); ++it) {
        for (const auto &sample : it.value()) {
            if (!terminate_one(sample.pid, sample.start_time, it.key()))
                errors.append(QCoreApplication::translate("Fora.Deck",
                                                          "PID %1: the process is protected, unavailable or changed.")
                                  .arg(sample.pid));
        }
    }
    if (!errors.isEmpty())
        throw std::runtime_error(errors.join('\n').toStdString());
}
