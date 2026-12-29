#ifndef FORADECK_NTFS_LISTING_H
#define FORADECK_NTFS_LISTING_H

#include <windows.h>

#include <cstddef>
#include <cstring>
#include <functional>
#include <vector>

#include "NtfsRecords.h"
#include "ServicePipe.h"

namespace ntfs_listing {
using ntfs_records::id;
using ntfs_records::text;
using ntfs_records::view;
using service_pipe::handle;
inline constexpr DWORD sharing = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
inline constexpr DWORD directory_flags = FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT;

std::wstring native(view value);
text final_path(HANDLE file);
id file_number(HANDLE file);
bool same(view left, view right);
text join(view path, view name);

struct directory_info {
    handle file;
    id number = 0;
    FILE_BASIC_INFO basic{};
    FILE_ID_INFO identity{};
};

// All path access runs as the interactive caller, including in the service. No volume device
// or journal is opened here. The journal provider binds the same root before opening its device.
class Root {
    text drive;

protected:
    text guid;
    text base;
    id root_id = 0;
    id root_created = 0;
    id serial = 0;
    using timer = service_pipe::clock_type;
    timer::duration access_time{};

    directory_info open_one(view path, id expected, bool *denied) const;
    directory_info check(view relative, id expected, bool *denied = nullptr,
                         std::vector<directory_info> *parents = nullptr);
    bool bind(view path);
    bool still_bound();
};

using emit_packet = std::function<bool(const service_protocol::bytes &)>;
bool measure(view root, id generation, std::uint32_t packet_size, const service_pipe::cancellation &stop,
             const emit_packet &send);

template <class Accept> bool parse_page(ntfs_records::block page, Accept accept) {
    constexpr auto header = offsetof(FILE_ID_EXTD_DIR_INFO, FileName);
    for (;;) {
        if (page.size() < header)
            return false;
        FILE_ID_EXTD_DIR_INFO info{};
        std::memcpy(&info, page.data(), header);
        const auto next = info.NextEntryOffset;
        const auto length = next ? next : page.size();
        if (length > page.size() || length < header || (next & 7) || !info.FileNameLength ||
            (info.FileNameLength & 1) || info.FileNameLength > 510 || info.FileNameLength > length - header)
            return false;
        text name(info.FileNameLength / 2, 0);
        std::memcpy(name.data(), page.data() + header, info.FileNameLength);
        if (name != u"." && name != u".." && !accept(info, std::move(name)))
            return false;
        if (!next)
            return true;
        page = page.subspan(next);
    }
}
}
#endif
