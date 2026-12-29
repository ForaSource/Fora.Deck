#ifndef FORADECK_WINDOWS_PROCESS_IDENTITY_H
#define FORADECK_WINDOWS_PROCESS_IDENTITY_H

#include <cstdint>

namespace foradeck {

struct windows_process_identity {
    std::uint32_t pid;
    std::uint32_t self;
    std::uint32_t shell;
    std::uint32_t session;
    std::uint32_t current_session;
    bool same_logon;
    bool critical;

    bool controllable() const {
        return pid && pid != self && pid != shell && session && session == current_session && same_logon && !critical;
    }
};

} // namespace foradeck

#endif // FORADECK_WINDOWS_PROCESS_IDENTITY_H
