#ifndef FORADECK_VOLUME_JOURNAL_H
#define FORADECK_VOLUME_JOURNAL_H

#include <windows.h>

#include "NtfsRecords.h"
#include "ServicePipe.h"

namespace volume_journal {
using ntfs_records::id;
using ntfs_records::text;
using service_pipe::handle;
inline constexpr DWORD sharing = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
inline constexpr DWORD directory_flags = FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT;

std::wstring native(ntfs_records::view value);
text final_path(HANDLE file);
id file_number(HANDLE file);
bool same(ntfs_records::view left, ntfs_records::view right);

class Volume {
    handle token;
    handle device;
    service_pipe::Connection &connection;

    bool read(DWORD code, void *input, DWORD size, void *output, DWORD capacity, DWORD &used, DWORD &error);

public:
    explicit Volume(service_pipe::Connection &channel) : connection(channel) {}
    bool open(const text &guid);
    service_protocol::bytes client_sid() const;
    std::optional<ntfs_records::journal_window> window();
    std::optional<ntfs_records::folders> enumerate();
    std::optional<ntfs_records::Changes> read_changes(id start, const ntfs_records::journal_window &end);
    text current_directory(id number) const;
    std::optional<std::vector<text>> linked_parents(id number, const text &guid) const;
};
}
#endif
