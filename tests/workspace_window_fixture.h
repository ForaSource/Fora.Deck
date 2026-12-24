#pragma once

#include <algorithm>
#include <mutex>

#include "WorkspaceWindowBackend.h"

class FakeBackend final : public WorkspaceWindowBackend {
    std::mutex lock;
    workspace_desktop desktop;

public:
    bool ignore_placement = false;
    explicit FakeBackend(workspace_desktop desktop) : desktop(std::move(desktop)) {}
    void windows(QVector<workspace_window> windows) {
        std::scoped_lock guard(lock);
        desktop.windows = std::move(windows);
    }
    workspace_desktop snapshot() override {
        std::scoped_lock guard(lock);
        return desktop;
    }
    bool activate(const workspace_window &window) override {
        std::scoped_lock guard(lock);
        return std::ranges::any_of(desktop.windows,
                                   [&](const auto &candidate) { return same_workspace_window(window, candidate); });
    }
    bool place(const workspace_window &window, const QRect &frame, const bool maximized) override {
        std::scoped_lock guard(lock);
        if (ignore_placement)
            return true;
        for (auto &candidate : desktop.windows)
            if (same_workspace_window(window, candidate)) {
                candidate.frame = frame;
                candidate.maximized = maximized;
                return true;
            }
        return false;
    }
};
