#include <windows.h>

#include <limits>
#include <winioctl.h>

#include "VolumeJournal.h"

namespace volume_journal {
using namespace ntfs_records;
namespace {
// No caller-supplied path is permitted in this scope. The service identity is used only for
// the verified volume GUID, read-only journal controls and internal resolution of journal IDs.
class VolumeRights {
    HANDLE client;
    bool switched;

public:
    explicit VolumeRights(HANDLE token) : client(token), switched(RevertToSelf() != FALSE) {}
    bool active() const { return switched; }
    ~VolumeRights() {
        if (switched && !SetThreadToken(nullptr, client))
            std::terminate();
    }
};

bool volume_guid(view name) {
    constexpr view pattern = u"\\\\?\\Volume{xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx}\\";
    if (name.size() != pattern.size())
        return false;
    for (std::size_t i = 0; i < name.size(); ++i) {
        const auto c = name[i];
        if (pattern[i] == u'x') {
            if (!(u'0' <= c && c <= u'9') && !(u'a' <= c && c <= u'f') && !(u'A' <= c && c <= u'F'))
                return false;
        } else if (pattern[i] != c)
            return false;
    }
    return true;
}
}

std::wstring native(view value) {
    return {value.begin(), value.end()};
}

text final_path(HANDLE file) {
    const auto needed = GetFinalPathNameByHandleW(file, nullptr, 0, VOLUME_NAME_GUID);
    if (!needed || needed > service_protocol::path_limit + 64)
        return {};
    std::wstring path(needed, 0);
    const auto written = GetFinalPathNameByHandleW(file, path.data(), needed, VOLUME_NAME_GUID);
    if (!written || written >= needed)
        return {};
    return {path.begin(), path.begin() + written};
}

id file_number(HANDLE file) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file, &info) || !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
        return 0;
    return (id(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
}

bool same(view left, view right) {
    if (left == right)
        return true;
    if (left.size() != right.size() || left.size() > service_protocol::path_limit + 64)
        return false;
    return CompareStringOrdinal(native(left).c_str(), static_cast<int>(left.size()), native(right).c_str(),
                                static_cast<int>(right.size()), TRUE) == CSTR_EQUAL;
}

bool Volume::open(const text &guid) {
    HANDLE client = nullptr;
    if (!volume_guid(guid) || !OpenThreadToken(GetCurrentThread(), TOKEN_QUERY | TOKEN_IMPERSONATE, TRUE, &client))
        return false;
    token.reset(client);
    const auto path = native(view(guid).substr(0, guid.size() - 1));
    VolumeRights rights(token.get());
    if (!rights.active())
        return false;
    device.reset(CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                             FILE_FLAG_OVERLAPPED, nullptr));
    return device.get() != INVALID_HANDLE_VALUE;
}

service_protocol::bytes Volume::client_sid() const {
    alignas(TOKEN_USER) std::array<std::uint8_t, sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE> storage{};
    DWORD count = 0;
    if (!GetTokenInformation(token.get(), TokenUser, storage.data(), static_cast<DWORD>(storage.size()), &count))
        return {};
    const auto sid = reinterpret_cast<const TOKEN_USER *>(storage.data())->User.Sid;
    if (!IsValidSid(sid))
        return {};
    const auto *first = static_cast<const std::uint8_t *>(sid);
    return {first, first + GetLengthSid(sid)};
}

bool Volume::read(DWORD code, void *input, DWORD size, void *output, DWORD capacity, DWORD &used, DWORD &error) {
    error = ERROR_CANCELLED;
    if (connection.disconnected() ||
        (code != FSCTL_QUERY_USN_JOURNAL && code != FSCTL_ENUM_USN_DATA && code != FSCTL_READ_USN_JOURNAL))
        return false;
    handle event(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!event)
        return false;
    OVERLAPPED operation{};
    operation.hEvent = event.get();
    {
        VolumeRights rights(token.get());
        if (!rights.active())
            return false;
        if (DeviceIoControl(device.get(), code, input, size, output, capacity, &used, &operation))
            return used <= capacity;
        error = GetLastError();
        if (error != ERROR_IO_PENDING)
            return false;
    }
    while (!connection.disconnected()) {
        const auto result = WaitForSingleObject(event.get(), 50);
        if (result == WAIT_TIMEOUT)
            continue;
        if (result == WAIT_OBJECT_0) {
            if (GetOverlappedResult(device.get(), &operation, &used, FALSE))
                return used <= capacity;
            error = GetLastError();
            return false;
        }
        break;
    }
    CancelIoEx(device.get(), &operation);
    GetOverlappedResult(device.get(), &operation, &used, TRUE);
    error = ERROR_CANCELLED;
    return false;
}

std::optional<journal_window> Volume::window() {
    USN_JOURNAL_DATA journal{};
    DWORD used = 0;
    DWORD error = 0;
    if (!read(FSCTL_QUERY_USN_JOURNAL, nullptr, 0, &journal, sizeof(journal), used, error) ||
        used < offsetof(USN_JOURNAL_DATA, MaximumSize) || !journal.UsnJournalID || journal.LowestValidUsn < 0 ||
        journal.FirstUsn < 0 || journal.NextUsn < std::max(journal.FirstUsn, journal.LowestValidUsn))
        return {};
    return journal_window{journal.UsnJournalID, static_cast<id>(std::max(journal.FirstUsn, journal.LowestValidUsn)),
                          static_cast<id>(journal.NextUsn)};
}

std::optional<folders> Volume::enumerate() {
#ifdef _MSC_VER
    MFT_ENUM_DATA_V0 request{};
#else
    MFT_ENUM_DATA request{};
#endif
    request.HighUsn = std::numeric_limits<USN>::max();
    folders result;
    std::size_t names = 0;
    service_protocol::bytes buffer(256 * 1024);
    for (;;) {
        DWORD used = 0;
        DWORD error = 0;
        if (!read(FSCTL_ENUM_USN_DATA, &request, sizeof(request), buffer.data(), static_cast<DWORD>(buffer.size()),
                  used, error)) {
            if (error == ERROR_HANDLE_EOF)
                return result;
            return {};
        }
        const auto next = parse(block(buffer).first(used), [&](record entry) {
            if (!(entry.attributes & directory) || (entry.attributes & reparse))
                return true;
            names += entry.name.size();
            if (result.size() >= 500000 || names > 16 * 1024 * 1024)
                return false;
            result.insert_or_assign(entry.object, location{entry.parent, std::move(entry.name)});
            return true;
        });
        if (!next || *next <= request.StartFileReferenceNumber)
            return {};
        request.StartFileReferenceNumber = *next;
    }
}

std::optional<Changes> Volume::read_changes(id start, const journal_window &end) {
    if (!end.accepts(end.journal, start))
        return {};
        // The operation has a fixed upper boundary. Changes written during catch-up belong to the next request.
#ifdef _MSC_VER
    READ_USN_JOURNAL_DATA_V0 request{};
#else
    READ_USN_JOURNAL_DATA request{};
#endif
    request.UsnJournalID = end.journal;
    request.ReasonMask = 0xffffffff;
    Changes changes;
    service_protocol::bytes buffer(256 * 1024);
    std::size_t total = 0;
    while (start < end.next) {
        request.StartUsn = static_cast<USN>(start);
        DWORD used = 0;
        DWORD error = 0;
        if (!read(FSCTL_READ_USN_JOURNAL, &request, sizeof(request), buffer.data(), static_cast<DWORD>(buffer.size()),
                  used, error))
            return {};
        total += used;
        if (total > 64 * 1024 * 1024)
            return {};
        const auto next = parse(block(buffer).first(used), [&](const record &entry) {
            return entry.usn >= start && (entry.usn >= end.next || changes.include(entry));
        });
        if (!next || *next <= start)
            return {};
        start = *next;
    }
    if (!changes.complete())
        return {};
    return changes;
}

text Volume::current_directory(id number) const {
    // A foreign protected parent should not invalidate the entire client's range. Resolve only
    // object IDs from the kernel journal here. Before reporting any name, Request checks the
    // selected root and reopens every parent under the original client token.
    VolumeRights rights(token.get());
    if (!rights.active())
        return {};
    FILE_ID_DESCRIPTOR descriptor{};
    descriptor.dwSize = sizeof(descriptor);
    descriptor.Type = FileIdType;
    descriptor.FileId.QuadPart = std::bit_cast<LONGLONG>(number);
    handle target(OpenFileById(device.get(), &descriptor, FILE_READ_ATTRIBUTES, sharing, nullptr, directory_flags));
    if (target.get() == INVALID_HANDLE_VALUE || file_number(target.get()) != number)
        return {};
    return final_path(target.get());
}

std::optional<std::vector<text>> Volume::linked_parents(id number, const text &guid) const {
    // Keep the caller's token throughout. A write through an alias can change an in-scope
    // file even when the single parent in the USN record lies outside the selected folder.
    std::vector<text> result;
    FILE_ID_DESCRIPTOR descriptor{};
    descriptor.dwSize = sizeof(descriptor);
    descriptor.Type = FileIdType;
    descriptor.FileId.QuadPart = std::bit_cast<LONGLONG>(number);
    handle file(
        OpenFileById(device.get(), &descriptor, FILE_READ_ATTRIBUTES, sharing, nullptr, FILE_FLAG_OPEN_REPARSE_POINT));
    if (file.get() == INVALID_HANDLE_VALUE)
        return result;
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file.get(), &info))
        return {};
    if (info.nNumberOfLinks < 2 || (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)))
        return result;
    const auto path = final_path(file.get());
    if (info.nNumberOfLinks > service_protocol::folder_limit || path.size() <= guid.size() ||
        !same(view(path).substr(0, guid.size()), guid))
        return {};
    std::vector<wchar_t> name(service_protocol::path_limit + 1);
    auto size = static_cast<DWORD>(name.size());
    const auto search = FindFirstFileNameW(native(path).c_str(), 0, &size, name.data());
    if (search == INVALID_HANDLE_VALUE)
        return {};
    const std::unique_ptr<void, decltype(&FindClose)> close(search, FindClose);
    std::size_t units = 0;
    for (;;) {
        const auto end = std::find(name.begin(), name.end(), L'\0');
        if (connection.disconnected() || end == name.end() || name.front() != L'\\')
            return {};
        const text link(name.begin() + 1, end);
        if (link.empty() || !valid_relative(link))
            return {};
        const auto slash = link.rfind(u'\\');
        result.push_back(slash == text::npos ? guid : guid + link.substr(0, slash));
        units += result.back().size();
        if (result.size() > info.nNumberOfLinks || units > 4 * 1024 * 1024)
            return {};
        size = static_cast<DWORD>(name.size());
        if (!FindNextFileNameW(search, &size, name.data())) {
            if (GetLastError() != ERROR_HANDLE_EOF || result.size() != info.nNumberOfLinks)
                return {};
            return result;
        }
    }
}
}
