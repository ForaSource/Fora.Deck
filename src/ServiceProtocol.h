#ifndef FORADECK_SERVICE_PROTOCOL_H
#define FORADECK_SERVICE_PROTOCOL_H

#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <vector>

// The standalone Windows service has no Qt, profile, plugin or database dependencies.
namespace service_protocol {
using bytes = std::vector<std::uint8_t>;
inline constexpr std::uint32_t magic = 0x46444D53;
inline constexpr std::uint32_t version = 1;
inline constexpr std::uint32_t metadata = 1;
inline constexpr std::uint32_t journal = 2;
inline constexpr std::uint32_t capabilities = 0;
inline constexpr std::uint32_t frame_limit = 64 * 1024;
inline constexpr std::uint32_t transfer_limit = 320 * 1024 * 1024;
inline constexpr std::uint32_t path_limit = 32700;
inline constexpr std::uint32_t cursor_limit = 512;

// A connection carries exactly one request. Closing it cancels that request.
enum class operation : std::uint32_t { hello = 1, snapshot, changes };
enum class status : std::uint32_t { ready = 1, batch, complete, denied, retry, incompatible };

class Writer {
    bytes data;

public:
    void number(std::uint32_t value) {
        for (int i = 0; i != 4; ++i) {
            data.push_back(static_cast<std::uint8_t>(value));
            value >>= 8;
        }
    }

    void wide(std::uint64_t value) {
        number(static_cast<std::uint32_t>(value));
        number(static_cast<std::uint32_t>(value >> 32));
    }

    void binary(std::span<const std::uint8_t> value) {
        number(static_cast<std::uint32_t>(value.size()));
        data.insert(data.end(), value.begin(), value.end());
    }

    void header(std::uint32_t code) {
        number(magic);
        number(version);
        number(code);
    }

    const bytes &buffer() const { return data; }
};

class Reader {
    std::span<const std::uint8_t> data;
    bool valid = true;

public:
    explicit Reader(std::span<const std::uint8_t> message) : data(message) {}

    std::uint32_t number() {
        if (data.size() < 4) {
            valid = false;
            return 0;
        }
        const auto value = std::uint32_t(data[0]) | std::uint32_t(data[1]) << 8 | std::uint32_t(data[2]) << 16 |
                           std::uint32_t(data[3]) << 24;
        data = data.subspan(4);
        return value;
    }

    std::uint64_t wide() {
        const auto low = number();
        return low | std::uint64_t(number()) << 32;
    }

    std::span<const std::uint8_t> binary(std::uint32_t maximum) {
        const auto size = number();
        if (!valid || size > maximum || data.size() < size) {
            valid = false;
            return {};
        }
        const auto field = data.first(size);
        data = data.subspan(size);
        return field;
    }

    bool header() { return number() == magic && number() == version; }
    bool done() const { return valid && data.empty(); }
    bool good() const { return valid; }
};
}
#endif
