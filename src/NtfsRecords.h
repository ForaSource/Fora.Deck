#ifndef FORADECK_NTFS_RECORDS_H
#define FORADECK_NTFS_RECORDS_H

#include <algorithm>
#include <bit>
#include <limits>
#include <map>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include "ServiceProtocol.h"

// Parsing is independent of the platform headers. Only the Windows service can read a journal.
namespace ntfs_records {
using id = std::uint64_t;
using text = std::u16string;
using view = std::u16string_view;
using block = std::span<const std::uint8_t>;

inline bool reserved(view value) {
    const auto period = value.find(u'.');
    value = value.substr(0, period);
    while (!value.empty() && value.back() == u' ')
        value.remove_suffix(1);
    if (value.size() < 3 || value.size() > 4)
        return false;
    const auto upper = [](char16_t c) { return c >= u'a' && c <= u'z' ? char16_t(c - 32) : c; };
    const char16_t prefix[]{upper(value[0]), upper(value[1]), upper(value[2])};
    const view name(prefix, 3);
    if (value.size() == 3)
        return name == u"CON" || name == u"PRN" || name == u"AUX" || name == u"NUL";
    return (name == u"COM" || name == u"LPT") &&
           ((u'0' <= value[3] && value[3] <= u'9') || value[3] == u'¹' || value[3] == u'²' || value[3] == u'³');
}

inline bool valid_name(view value) {
    if (value.empty() || value.size() > 255 || value.back() == u'.' || value.back() == u' ')
        return false;
    bool pair = false;
    for (const auto c : value) {
        if (c < 32 || c == u'/' || c == u'\\' || c == u':' || c == u'?' || c == u'*' || c == u'|' || c == u'<' ||
            c == u'>' || c == u'"')
            return false;
        if (pair != (0xdc00 <= c && c <= 0xdfff))
            return false;
        pair = 0xd800 <= c && c <= 0xdbff;
    }
    return !pair && !reserved(value);
}

inline bool valid_relative(view path) {
    if (path.size() > service_protocol::path_limit)
        return false;
    while (!path.empty()) {
        const auto separator = path.find(u'\\');
        if (!valid_name(path.substr(0, separator)))
            return false;
        if (separator == view::npos)
            return true;
        path.remove_prefix(separator + 1);
        if (path.empty())
            return false;
    }
    return true;
}

struct journal_window {
    id journal = 0;
    id first = 0;
    id next = 0;

    bool accepts(id previous, id position) const {
        return journal && previous == journal && first <= position && position <= next;
    }
};

struct record {
    id object;
    id parent;
    id usn;
    std::uint32_t reason;
    std::uint32_t attributes;
    text name;
};

inline constexpr std::uint32_t directory = 0x10;
inline constexpr std::uint32_t reparse = 0x400;
inline constexpr std::uint32_t renamed_from = 0x1000;
inline constexpr std::uint32_t renamed_to = 0x2000;
inline constexpr std::uint32_t hard_link = 0x10000;
inline constexpr std::uint32_t security = 0x800;
inline constexpr std::uint32_t removed = 0x200;
inline constexpr std::uint32_t created = 0x100;
inline constexpr std::uint32_t redirect = 0x100000;

template <class Number> Number field(block bytes, std::size_t offset) {
    Number result{};
    std::memcpy(&result, bytes.data() + offset, sizeof(result));
    if constexpr (std::endian::native == std::endian::big)
        return std::byteswap(result);
    return result;
}

// Constructed from the live impersonation token and directory handle on every request.
// The cursor is compared with this observation, never used to open a volume or authorize a path.
struct journal_key {
    service_protocol::purpose selection{};
    std::uint32_t depth = 0;
    service_protocol::bytes sid;
    text guid;
    id serial = 0;
    id root = 0;
    id created = 0;

    service_protocol::bytes encode(const journal_window &at) const {
        service_protocol::Writer output;
        output.header(static_cast<std::uint32_t>(selection));
        output.number(depth);
        output.binary(sid);
        output.text(guid);
        output.wide(serial);
        output.wide(root);
        output.wide(created);
        output.wide(at.journal);
        output.wide(at.next);
        return output.buffer();
    }

    std::optional<id> resume(const service_protocol::bytes &position, const journal_window &now) const {
        if (sid.empty() || !root || guid.empty() || position.size() < sizeof(id))
            return {};
        const auto next = field<id>(position, position.size() - sizeof(id));
        if (!now.accepts(now.journal, next) || encode({now.journal, now.first, next}) != position)
            return {};
        return next;
    }
};

// Both FSCTLs return an eight-byte continuation followed by variable-sized USN_RECORD_V2 records.
template <class Accept> std::optional<id> parse(block bytes, Accept accept) {
    if (bytes.size() < sizeof(id))
        return {};
    const auto continuation = field<id>(bytes, 0);
    bytes = bytes.subspan(sizeof(id));
    while (!bytes.empty()) {
        constexpr std::size_t fixed = 60;
        if (bytes.size() < fixed)
            return {};
        const auto length = field<std::uint32_t>(bytes, 0);
        const auto count = field<std::uint16_t>(bytes, 56);
        const auto offset = field<std::uint16_t>(bytes, 58);
        if (field<std::uint16_t>(bytes, 4) != 2 || field<std::uint16_t>(bytes, 6) != 0 || length > bytes.size() ||
            length < fixed || (length & 7) || !count || (count & 1) || count > 510 || offset < fixed || (offset & 1) ||
            offset > length || count > length - offset)
            return {};
        record item{field<id>(bytes, 8),
                    field<id>(bytes, 16),
                    field<id>(bytes, 24),
                    field<std::uint32_t>(bytes, 40),
                    field<std::uint32_t>(bytes, 52),
                    {}};
        if (!item.object || !item.parent || item.usn > static_cast<id>(std::numeric_limits<std::int64_t>::max()))
            return {};
        if ((item.attributes & directory) != 0) {
            item.name.resize(count / 2);
            std::memcpy(item.name.data(), bytes.data() + offset, count);
        }
        if (!accept(std::move(item)))
            return {};
        bytes = bytes.subspan(length);
    }
    return continuation;
}

struct location {
    id parent;
    text name;
};
using folders = std::unordered_map<id, location>;

// An orphan or cycle is not a path. MFT names are hints only and never go directly on the wire.
inline std::optional<text> resolve(const folders &tree, id root, id object) {
    std::vector<view> components;
    std::size_t size = 0;
    while (object != root) {
        if (components.size() >= tree.size() || components.size() >= 512)
            return {};
        const auto it = tree.find(object);
        if (it == tree.end() || it->second.parent == object || !valid_name(it->second.name))
            return {};
        size += it->second.name.size() + !components.empty();
        if (size > service_protocol::path_limit)
            return {};
        components.push_back(it->second.name);
        object = it->second.parent;
    }
    text result;
    result.reserve(size);
    for (auto i = components.rbegin(); i != components.rend(); ++i) {
        if (!result.empty())
            result += u'\\';
        result += *i;
    }
    return result;
}

// The journal has no reliable byte deltas. Re-read the current, permitted parent on both sides
// of a rename. A hard-link change or an unpaired rename needs wider reconciliation.
class Changes {
    std::unordered_set<id> renaming;
    std::unordered_set<id> modified;
    std::unordered_map<id, id> removed_directories;
    std::map<id, bool> affected;
    id last = 0;

public:
    bool include(const record &item) {
        if (item.usn < last || !item.parent || !item.object || (item.reason & hard_link))
            return false;
        if (item.usn == last && last)
            return true;
        last = item.usn;
        // File data, basic information, ACL and compression changes can affect other names
        // of the same object. The journal only names one parent for such a write.
        constexpr std::uint32_t common_fields = 0x7 | 0x8000 | security | 0x20000;
        if (!(item.attributes & directory) && (item.reason & common_fields)) {
            modified.insert(item.object);
            if (modified.size() > 16384)
                return false;
        }
        if ((item.attributes & directory) && (item.reason & removed)) {
            removed_directories.insert_or_assign(item.object, item.parent);
            if (removed_directories.size() > service_protocol::folder_limit)
                return false;
        }
        if (item.reason & renamed_from)
            renaming.insert(item.object);
        if ((item.reason & renamed_to) && !renaming.erase(item.object))
            return false;
        const bool recursive = (item.attributes & directory) &&
                               (item.reason & (renamed_from | renamed_to | created | removed | security | redirect));
        affected[item.parent] |= recursive;
        return affected.size() <= service_protocol::folder_limit && renaming.size() <= service_protocol::folder_limit;
    }

    bool complete() const { return renaming.empty(); }
    const auto &writes() const { return modified; }
    // A child event can precede deletion of the whole subtree. Use the nearest surviving
    // parent in this confirmed range, without opening now-deleted IDs or returning old names.
    std::optional<std::map<id, bool>> parents() const {
        if (!complete())
            return {};
        std::map<id, bool> result;
        for (const auto &[number, recursive] : affected) {
            auto parent = number;
            std::size_t depth = 0;
            for (;;) {
                const auto removed = removed_directories.find(parent);
                if (removed == removed_directories.end())
                    break;
                if (++depth > removed_directories.size() || depth > 512)
                    return {};
                parent = removed->second;
            }
            result[parent] |= recursive || depth != 0;
        }
        return result;
    }
};
}
#endif
