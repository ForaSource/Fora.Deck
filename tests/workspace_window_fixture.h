#pragma once

#include <algorithm>
#include <atomic>
#include <mutex>

#include "WorkspaceWindowBackend.h"

class FakeBackend final : public WorkspaceWindowBackend {
    std::mutex lock;
    workspace_desktop desktop;

public:
    bool ignore_placement = false;
    std::atomic_int activation_count{0};
    std::atomic_int placement_count{0};
    quint32 destination_dpi = 0;
    bool defer_dpi = false;
    std::optional<workspace_desktop> transient;
    std::optional<workspace_window> appearing_on_activation;
    QPoint manual_offset;
    explicit FakeBackend(workspace_desktop desktop) : desktop(std::move(desktop)) {}
    void windows(QVector<workspace_window> windows) {
        std::scoped_lock guard(lock);
        desktop.windows = std::move(windows);
    }
    workspace_desktop snapshot() override {
        std::scoped_lock guard(lock);
        if (transient) {
            auto first = std::move(*transient);
            transient.reset();
            return first;
        }
        return desktop;
    }
    bool activate(const workspace_window &window) override {
        std::scoped_lock guard(lock);
        ++activation_count;
        if (appearing_on_activation)
            desktop.windows.append(*appearing_on_activation);
        return std::ranges::any_of(desktop.windows,
                                   [&](const auto &candidate) { return same_workspace_window(window, candidate); });
    }
    bool place(const workspace_window &window, const QRect &frame, const bool maximized) override {
        std::scoped_lock guard(lock);
        ++placement_count;
        if (ignore_placement)
            return true;
        for (auto &candidate : desktop.windows)
            if (same_workspace_window(window, candidate)) {
                candidate.frame = frame;
                if (destination_dpi && candidate.dpi && candidate.dpi != destination_dpi) {
                    if (defer_dpi) {
                        transient = desktop;
                        transient->windows.detach();
                    }
                    candidate.frame.setSize(frame.size() * (double(destination_dpi) / candidate.dpi));
                    candidate.frame.translate(manual_offset);
                    candidate.dpi = destination_dpi;
                }
                candidate.maximized = maximized;
                return true;
            }
        return false;
    }
};
