#include <windows.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cwchar>
#include <mutex>
#include <sddl.h>
#include <thread>
#include <winsvc.h>

#include "NtfsProvider.h"
#include "ServicePipe.h"

namespace {
using namespace service_pipe;
using namespace std::chrono_literals;
constexpr std::size_t clients = 4;
constexpr ULONGLONG idle_ms = 90000;
SERVICE_STATUS_HANDLE registration = nullptr;
std::atomic_bool stopping{false};
std::mutex lifecycle;
unsigned active = 0;
ULONGLONG last_activity = 0;

void report(DWORD state, DWORD error = NO_ERROR) {
    SERVICE_STATUS details{};
    details.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    details.dwCurrentState = state;
    details.dwControlsAccepted = state == SERVICE_RUNNING ? SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN : 0;
    details.dwWin32ExitCode = error;
    if (state == SERVICE_START_PENDING || state == SERVICE_STOP_PENDING) {
        details.dwCheckPoint = 1;
        details.dwWaitHint = 10000;
    }
    SetServiceStatus(registration, &details);
}

DWORD WINAPI control(DWORD code, DWORD, void *, void *) {
    switch (code) {
    case SERVICE_CONTROL_STOP:
    case SERVICE_CONTROL_SHUTDOWN:
        stopping.store(true);
        return NO_ERROR;
    case SERVICE_CONTROL_INTERROGATE:
        return NO_ERROR;
    default:
        return ERROR_CALL_NOT_IMPLEMENTED;
    }
}

class ClientIdentity {
    bool impersonating = false;

public:
    bool identify(HANDLE pipe) {
        impersonating = ImpersonateNamedPipeClient(pipe);
        if (!impersonating)
            return false;
        HANDLE token = nullptr;
        if (!OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &token))
            return false;
        handle close(token);
        SECURITY_IMPERSONATION_LEVEL level{};
        DWORD size = 0;
        return GetTokenInformation(token, TokenImpersonationLevel, &level, sizeof(level), &size) &&
               level >= SecurityImpersonation;
    }

    ~ClientIdentity() {
        // Never reuse a worker with an uncertain security context.
        if (impersonating && !RevertToSelf())
            std::terminate();
    }
};

bool dispatch(HANDLE pipe, const bytes &request) {
    Connection channel(pipe, [] { return stopping.load(); }, 240s);
    ClientIdentity identity;
    if (!identity.identify(pipe))
        return channel.reply(status::denied);
    Reader input(request);
    if (!input.header())
        return channel.reply(status::incompatible);
    const auto command = static_cast<operation>(input.number());
    if (command == operation::hello && input.done()) {
        Writer response;
        response.header(static_cast<std::uint32_t>(status::ready));
        response.number(capabilities);
        return channel.send(response.buffer());
    }
    if (command == operation::snapshot || command == operation::changes || command == operation::measure)
        return ntfs_provider::process(command, input, channel);
    return channel.reply(status::incompatible);
}

void serve(HANDLE pipe) {
    const auto stopped = [] { return stopping.load(); };
    while (!stopped()) {
        if (!Connection(pipe, stopped, 120s).accept()) {
            DisconnectNamedPipe(pipe);
            continue;
        }
        {
            std::lock_guard lock(lifecycle);
            if (stopped())
                break;
            ++active;
        }
        try {
            bytes request;
            if (Connection(pipe, stopped, 3s).read(request) && dispatch(pipe, request)) {
                // DisconnectNamedPipe would discard unread replies. Wait briefly for the client to close.
                bytes ignored;
                Connection(pipe, stopped, 2s).read(ignored);
            }
        } catch (const std::exception &) {
            // A malformed or interrupted session never owns the listener or another client's worker.
        }
        DisconnectNamedPipe(pipe);
        {
            std::lock_guard lock(lifecycle);
            --active;
            last_activity = GetTickCount64();
        }
    }
}

DWORD run() {
    // Keep the interactive client's ACE in sync with the rights requested by the desktop.
    wchar_t acl[80]{};
    if (std::swprintf(acl, std::size(acl), L"O:SYD:P(A;;GA;;;SY)(A;;0x%08lX;;;IU)", client_access) <= 0)
        return ERROR_INVALID_ACL;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(acl, SDDL_REVISION_1, &descriptor, nullptr))
        return GetLastError();
    std::unique_ptr<void, decltype(&LocalFree)> free_descriptor(descriptor, LocalFree);
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), descriptor, FALSE};
    std::array<handle, clients> pipes;
    for (std::size_t i = 0; i < pipes.size(); ++i) {
        pipes[i].reset(
            CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | (i ? 0 : FILE_FLAG_FIRST_PIPE_INSTANCE),
                             PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                             static_cast<DWORD>(clients), frame_limit, frame_limit, 100, &security));
        if (pipes[i].get() == INVALID_HANDLE_VALUE)
            return GetLastError();
    }
    std::array<std::jthread, clients> workers;
    last_activity = GetTickCount64();
    try {
        for (std::size_t i = 0; i < workers.size(); ++i)
            workers[i] = std::jthread(serve, pipes[i].get());
    } catch (const std::exception &) {
        stopping.store(true);
        return ERROR_NOT_ENOUGH_MEMORY;
    }
    report(SERVICE_RUNNING);
    while (!stopping.load()) {
        Sleep(100);
        std::lock_guard lock(lifecycle);
        if (!active && GetTickCount64() - last_activity >= idle_ms)
            stopping.store(true);
    }
    report(SERVICE_STOP_PENDING);
    return NO_ERROR;
}

void WINAPI service_main(DWORD, LPWSTR *) {
    registration = RegisterServiceCtrlHandlerExW(service_name, control, nullptr);
    if (!registration)
        return;
    report(SERVICE_START_PENDING);
    const auto result = run();
    report(SERVICE_STOPPED, result);
}
}

int main() {
    if (!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32))
        return 1;
    wchar_t identity[] = L"Fora.Service";
    SERVICE_TABLE_ENTRYW services[] = {{identity, service_main}, {nullptr, nullptr}};
    return StartServiceCtrlDispatcherW(services) ? 0 : 1;
}
