#pragma once

#include <windows.h>

#include <bit>

class NativeDpiScope {
    using set_dpi_context = decltype(&SetThreadDpiAwarenessContext);

    // Early Windows 10 builds lack this API. Keep the thread's existing context on those builds.
    static set_dpi_context setter() {
        static const auto function = std::bit_cast<set_dpi_context>(
            GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext"));
        return function;
    }

    DPI_AWARENESS_CONTEXT previous_ = nullptr;

public:
    NativeDpiScope() {
        if (const auto set_context = setter()) {
            previous_ = set_context(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
            if (!previous_)
                previous_ = set_context(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE);
        }
    }

    NativeDpiScope(const NativeDpiScope &) = delete;
    NativeDpiScope &operator=(const NativeDpiScope &) = delete;

    ~NativeDpiScope() {
        if (previous_)
            setter()(previous_);
    }
};
