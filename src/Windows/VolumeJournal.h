#ifndef FORADECK_VOLUME_JOURNAL_H
#define FORADECK_VOLUME_JOURNAL_H

#include <windows.h>

#include "NtfsListing.h"

namespace volume_journal {
using ntfs_listing::directory_flags;
using ntfs_listing::file_number;
using ntfs_listing::final_path;
using ntfs_listing::native;
using ntfs_listing::same;
using ntfs_listing::sharing;
using ntfs_records::id;
using ntfs_records::text;
using service_pipe::handle;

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
