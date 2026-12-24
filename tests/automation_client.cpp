#include <windows.h>

#include <cstdio>

namespace {
#ifdef FORADECK_SECOND_CLIENT
constexpr auto window_class = L"ForaDeckTestTunnel";
constexpr auto action = L"Join";
constexpr auto idle = L"Offline";
constexpr auto ready = L"Online";
constexpr int button_id = 207;
constexpr int status_id = 208;
constexpr int button_y = 68;
constexpr int status_y = 16;
#else
constexpr auto window_class = L"ForaDeckTestSession";
constexpr auto action = L"Connect";
constexpr auto idle = L"Disconnected";
constexpr auto ready = L"Connected";
constexpr int button_id = 101;
constexpr int status_id = 102;
constexpr int button_y = 16;
constexpr int status_y = 68;
#endif

LRESULT CALLBACK handle_event(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_COMMAND && LOWORD(wparam) == button_id && HIWORD(wparam) == BN_CLICKED) {
        std::puts("invoked");
        std::fflush(stdout);
        SetWindowTextW(GetDlgItem(window, status_id), L"Connecting");
        SetTimer(window, 1, 450, nullptr);
        return 0;
    }
    if (message == WM_TIMER) {
        if (wparam == 1) {
            KillTimer(window, 1);
            SetWindowTextW(GetDlgItem(window, status_id), ready);
        } else {
            DestroyWindow(window);
        }
        return 0;
    }
    if (message == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}
}

int main(int argc, char **) {
    SetProcessDPIAware();
    const auto instance = GetModuleHandleW(nullptr);
    WNDCLASSW type{};
    type.hInstance = instance;
    type.lpfnWndProc = handle_event;
    type.lpszClassName = window_class;
    type.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    if (!RegisterClassW(&type))
        return 1;
    const auto window =
        CreateWindowExW(0, window_class, L"Fora.Deck test client", WS_OVERLAPPEDWINDOW, argc > 1 ? 250 : 30,
                        argc > 1 ? 120 : 30, 240, 175, nullptr, nullptr, instance, nullptr);
    if (!window)
        return 2;
    const auto button =
        CreateWindowExW(0, L"BUTTON", action, WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 14, button_y, 174, 36, window,
                        reinterpret_cast<HMENU>(static_cast<INT_PTR>(button_id)), instance, nullptr);
    const auto status = CreateWindowExW(0, L"STATIC", idle, WS_CHILD | WS_VISIBLE, 14, status_y, 174, 26, window,
                                        reinterpret_cast<HMENU>(static_cast<INT_PTR>(status_id)), instance, nullptr);
    if (!button || !status)
        return 3;
    SetWindowPos(window, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetTimer(window, 2, 20000, nullptr);
    RECT button_rect{}, status_rect{};
    if (!GetWindowRect(button, &button_rect) || !GetWindowRect(status, &status_rect))
        return 4;
    std::printf("%llu %ld %ld %ld %ld\n", reinterpret_cast<unsigned long long>(window), button_rect.left + 12,
                button_rect.top + 10, status_rect.left + 12, status_rect.top + 9);
    std::fflush(stdout);
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return 0;
}
