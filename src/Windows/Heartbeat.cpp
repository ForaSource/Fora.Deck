#include <windows.h>
#include <tlhelp32.h>

#include <bit>
#include <iterator>
#include <memory>
#include <psapi.h>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>

#include "Application.h"
#include "Heartbeat.h"
#include "PathHelpers.h"

namespace {
using unique_handle = std::unique_ptr<void, decltype(&CloseHandle)>;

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
            visitor(entry.th32ProcessID, QString::fromWCharArray(entry.szExeFile));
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
    DWORD shell_pid = 0;
    GetWindowThreadProcessId(GetShellWindow(), &shell_pid);
    if (!pid || !start_time || executable.isEmpty() || pid == GetCurrentProcessId() || pid == shell_pid)
        return target;
    target.reset(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE | access, FALSE, pid));
    using critical_query = BOOL(WINAPI *)(HANDLE, PBOOL);
    static const auto critical =
        std::bit_cast<critical_query>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "IsProcessCritical"));
    BOOL system = TRUE;
    LUID ours{}, other{};
    DWORD session = 0;
    if (!target || !critical || !critical(target.get(), &system) || system || !ProcessIdToSessionId(pid, &session) ||
        !session || !logon_session(GetCurrentProcess(), ours) || !logon_session(target.get(), other) ||
        ours.HighPart != other.HighPart || ours.LowPart != other.LowPart ||
        read_sample(target.get(), pid, false, false).start_time != start_time ||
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
    const bool success = visit_processes([&](DWORD pid, const QString &name) {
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

Heartbeat::system_sample Heartbeat::sample_system(const bool memory, const bool cpu) {
    system_sample result;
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
    result.available = visit_processes([&](DWORD pid, const QString &name) {
        const unique_handle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid), &CloseHandle);
        if (!process) {
            result.processes.append({{pid}, name, {}});
            return;
        }
        const auto path = process_path(process.get());
        result.processes.append(
            {read_sample(process.get(), pid, memory, cpu), path.isEmpty() ? name : QFileInfo(path).fileName(), path});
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
            const auto fail = [&](const DWORD error) {
                errors.append(
                    QCoreApplication::translate("Fora.Deck", "PID %1: %2")
                        .arg(sample.pid)
                        .arg(QString::fromStdString(std::system_category().message(static_cast<int>(error)))));
            };
            if (sample.pid == GetCurrentProcessId()) {
                errors.append(QCoreApplication::translate("Fora.Deck", "Fora.Deck cannot terminate itself here."));
                continue;
            }
            const unique_handle process(
                OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, sample.pid),
                &CloseHandle);
            if (!process) {
                const auto error = GetLastError();
                if (error != ERROR_INVALID_PARAMETER)
                    fail(error);
                continue;
            }
            if (WaitForSingleObject(process.get(), 0) == WAIT_OBJECT_0)
                continue;
            FILETIME created{}, exited{}, kernel{}, user{};
            if (!GetProcessTimes(process.get(), &created, &exited, &kernel, &user)) {
                fail(GetLastError());
                continue;
            }
            const auto start_time = (quint64(created.dwHighDateTime) << 32) | created.dwLowDateTime;
            if (!sample.start_time || start_time != sample.start_time)
                continue;
            const auto [alive, error] =
                check_process_handle(process.get(), QDir::toNativeSeparators(it.key()).toStdWString());
            if (error)
                fail(error);
            else if (alive && !TerminateProcess(process.get(), 1))
                fail(GetLastError());
        }
    }
    if (!errors.isEmpty())
        throw std::runtime_error(errors.join('\n').toStdString());
}
