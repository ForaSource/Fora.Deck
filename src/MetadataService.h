#ifndef FORADECK_METADATA_SERVICE_H
#define FORADECK_METADATA_SERVICE_H

#include <cstdint>
#include <string_view>

#include "ServiceProtocol.h"

namespace metadata_service {
enum class entry : unsigned { search = 1, drives = 2 };
enum class state { absent, stopped, ready, incompatible, unavailable, access_denied };
enum class action { install, update, remove };
enum class outcome { success, cancelled, failed, restart_required };

struct availability {
    state current = state::unavailable;
    bool verified_package = false;
    bool managed = false;
    bool newer_package = false;
    bool matches_package = false;
    bool package_unverified = false;
    bool package_expected = false;
    bool local_build = false;
    bool different_build = false;

    constexpr void compare_products(std::wstring_view installed, std::wstring_view verified, bool same_version) {
        managed = !installed.empty();
        verified_package = !verified.empty();
        // A rebuild can change the signing identity without changing the product version.
        const bool comparable = managed && verified_package && same_version;
        matches_package = comparable && installed == verified;
        different_build = comparable && installed != verified;
    }
};

struct preferences {
    unsigned seen = 0;
    bool disabled = false;

    bool accepts(entry source, bool explicit_action) const {
        return explicit_action && !disabled && !(seen & static_cast<unsigned>(source));
    }
};

constexpr bool offer(const availability &service) {
    return service.current == state::absent && !service.managed && service.verified_package;
}

// Keep one pending offer per profile while the asynchronous probe or dialog is active.
struct offer_queue {
    unsigned pending = 0;
    bool request(const preferences &saved, entry source, bool explicit_action) {
        if (!saved.accepts(source, explicit_action))
            return false;
        const auto first = pending == 0;
        pending |= static_cast<unsigned>(source);
        return first;
    }

    preferences resolve(preferences saved, bool disabled) {
        saved.seen |= pending;
        saved.disabled |= disabled;
        pending = 0;
        return saved;
    }
};

constexpr bool allowed(action operation, const availability &service) {
    switch (operation) {
    case action::install:
        return offer(service);
    case action::update:
        // Only a locally signed MSI is built to replace a different product at the same version.
        return service.managed && service.verified_package && !service.matches_package &&
               (service.newer_package || (service.local_build && service.different_build));
    case action::remove:
        return service.managed;
    }
    return false;
}

inline state handshake(const service_protocol::bytes &response) {
    using namespace service_protocol;
    Reader reply(response);
    if (!reply.header())
        return state::incompatible;
    const auto code = static_cast<status>(reply.number());
    if (code == status::incompatible)
        return state::incompatible;
    if (code == status::denied && reply.done())
        return state::access_denied;
    if (code != status::ready)
        return state::unavailable;
    const auto available = reply.number();
    if (!reply.done())
        return state::unavailable;
    return (available & (metadata | journal)) == (metadata | journal) ? state::ready : state::incompatible;
}

struct result {
    availability after;
    outcome operation = outcome::failed;
};

// Elevation is reachable only from explicit, confirmed management actions. Every outcome is
// reconciled with SCM, including a denied UAC prompt or a concurrent change by another profile.
template <class Probe, class Apply> result manage(action operation, Probe probe, Apply apply) {
    const auto before = probe(false);
    if (!allowed(operation, before))
        return {before};
    const auto changed = apply(operation);
    const auto after = probe(changed == outcome::success && operation != action::remove);
    const bool expected = operation == action::remove ? after.current == state::absent && !after.managed
                                                      : after.current == state::ready && after.managed &&
                                                            after.matches_package && !after.newer_package;
    return {after, changed == outcome::success && !expected ? outcome::failed : changed};
}

#ifdef _WIN32
// The desktop entry point opts in after processing startup checks and non-GUI commands.
void enable_client();
bool enabled();
availability inspect(bool start);
result change(action operation);
#endif
}
#endif
