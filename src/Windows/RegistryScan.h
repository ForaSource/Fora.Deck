#ifndef FORADECK_REGISTRY_SCAN_H
#define FORADECK_REGISTRY_SCAN_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <QObject>
#include <set>
#include <string>
#include <vector>

#include "Application.h"

namespace foradeck {

std::unique_ptr<QObject> watch_app_paths(std::function<void()> changed);

class ComScope {
    std::int32_t result;

public:
    ComScope();
    ~ComScope();
};

enum class registry_scope { current_user, local_machine };

struct registry_source {
    registry_scope scope;
    std::uint32_t view; // KEY_WOW64_32KEY or KEY_WOW64_64KEY flag.
    std::wstring key;
};

struct scan_issue {
    registry_source source;
    std::wstring operation;
    std::int32_t error; // Win32 error code.
    bool missing_target = false;
    std::wstring target{};
};

namespace detail {
inline constexpr wchar_t app_paths_key[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths";

class RegistryTargets {
    struct OrdinalLess {
        bool operator()(const std::wstring &left, const std::wstring &right) const;
    };
    std::set<std::wstring, OrdinalLess> seen;
    const std::atomic_bool &stop;

public:
    explicit RegistryTargets(const std::atomic_bool &stop) : stop(stop) {}
    bool cancelled() const { return stop.load(); }
    bool accept(const std::wstring &path) { return !cancelled() && seen.insert(path).second; }
};

bool is_uninstaller(const app_record &record);
} // namespace detail

// Count unique existing EXEs; returning false from the callback cancels metadata reads.
using registry_progress = std::function<bool(std::size_t, std::size_t)>;
std::vector<::Application> scan_registry_applications(std::vector<scan_issue> *issues = nullptr,
                                                      const registry_progress &progress = {});
std::vector<::Application> scan_registry_applications(std::vector<scan_issue> *issues,
                                                      const registry_progress &progress,
                                                      const std::atomic_bool &cancelled);

} // namespace foradeck

#endif // FORADECK_REGISTRY_SCAN_H
