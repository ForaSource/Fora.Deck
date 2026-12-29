#ifndef FORADECK_SERVICE_PIPE_H
#define FORADECK_SERVICE_PIPE_H

#include <windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <functional>
#include <memory>
#include <utility>

#include "ServiceProtocol.h"

namespace service_pipe {
using namespace service_protocol;
inline constexpr wchar_t name[] = LR"(\\.\pipe\Fora.Service.Metadata)";
inline constexpr wchar_t service_name[] = L"Fora.Service";
// CreateFileW also requests attribute reads. GENERIC_WRITE would let a client
// create another server instance through the shared FILE_APPEND_DATA bit.
inline constexpr DWORD client_access =
    SYNCHRONIZE | READ_CONTROL | FILE_READ_ATTRIBUTES | FILE_READ_DATA | FILE_WRITE_DATA;
static_assert((client_access & FILE_READ_ATTRIBUTES) != 0 && (client_access & FILE_CREATE_PIPE_INSTANCE) == 0);
using clock_type = std::chrono::steady_clock;
using cancellation = std::function<bool()>;

struct close_handle {
    void operator()(HANDLE value) const {
        if (value && value != INVALID_HANDLE_VALUE)
            CloseHandle(value);
    }
};
using handle = std::unique_ptr<void, close_handle>;

// Only the desktop client implements this factory.
handle connect_service(bool start, const cancellation &stop);

class Connection {
    HANDLE pipe;
    cancellation stop;
    clock_type::time_point deadline;
    std::uint32_t remaining = transfer_limit;
    handle event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};

    bool finish(OVERLAPPED &operation, DWORD &transferred, clock_type::time_point until) const {
        while (!cancelled() && clock_type::now() < until) {
            const auto result = WaitForSingleObject(operation.hEvent, 50);
            if (result == WAIT_OBJECT_0)
                return GetOverlappedResult(pipe, &operation, &transferred, FALSE);
            if (result != WAIT_TIMEOUT)
                break;
        }
        // An overlapped operation owns its buffer and OVERLAPPED until cancellation completes.
        CancelIoEx(pipe, &operation);
        GetOverlappedResult(pipe, &operation, &transferred, TRUE);
        return false;
    }

    bool transfer(bool writing, void *buffer, DWORD size) {
        if (size > remaining || !event)
            return false;
        remaining -= size;
        auto *next = static_cast<std::uint8_t *>(buffer);
        const auto until = clock_type::now() + (writing ? std::chrono::seconds(5) : std::chrono::seconds(60));
        while (size) {
            if (cancelled() || !ResetEvent(event.get()))
                return false;
            OVERLAPPED pending{};
            pending.hEvent = event.get();
            DWORD processed = 0;
            const auto ok = writing ? WriteFile(pipe, next, size, &processed, &pending)
                                    : ReadFile(pipe, next, size, &processed, &pending);
            if (!ok && (GetLastError() != ERROR_IO_PENDING || !finish(pending, processed, until)))
                return false;
            if (!processed || processed > size)
                return false;
            size -= processed;
            next += processed;
        }
        return true;
    }

public:
    Connection(HANDLE channel, cancellation stopped, std::chrono::seconds lifetime)
        : pipe(channel), stop(std::move(stopped)), deadline(clock_type::now() + lifetime) {}

    bool cancelled() const { return (stop && stop()) || clock_type::now() >= deadline; }

    bool disconnected() const {
        DWORD available = 0;
        // A second request on a connection is invalid. No server state survives a disconnect.
        return cancelled() || !PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr) || available;
    }

    bool accept() const {
        if (!event)
            return false;
        OVERLAPPED operation{};
        operation.hEvent = event.get();
        if (ConnectNamedPipe(pipe, &operation))
            return true;
        const auto error = GetLastError();
        DWORD ignored = 0;
        return error == ERROR_PIPE_CONNECTED || (error == ERROR_IO_PENDING && finish(operation, ignored, deadline));
    }

    bool send(const bytes &message) {
        if (message.empty() || message.size() > frame_limit)
            return false;
        auto size = static_cast<DWORD>(message.size());
        return transfer(true, &size, sizeof(size)) && transfer(true, const_cast<std::uint8_t *>(message.data()), size);
    }

    bool read(bytes &message) {
        DWORD size = 0;
        if (!transfer(false, &size, sizeof(size)) || !size || size > frame_limit)
            return false;
        message.resize(size);
        return transfer(false, message.data(), size);
    }

    bool reply(status code) {
        Writer response;
        response.header(static_cast<std::uint32_t>(code));
        return send(response.buffer());
    }
};
}
#endif
