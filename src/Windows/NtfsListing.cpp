#include <windows.h>

#include <array>
#include <cwchar>
#include <unordered_set>

#include "NtfsListing.h"

namespace ntfs_listing {
using namespace service_protocol;
using namespace ntfs_records;

std::wstring native(view value) {
    return {value.begin(), value.end()};
}

text final_path(HANDLE file) {
    // Most paths fit the first call. Allocate only for long paths.
    std::array<wchar_t, 512> local;
    const auto needed =
        GetFinalPathNameByHandleW(file, local.data(), static_cast<DWORD>(local.size()), VOLUME_NAME_GUID);
    if (!needed || needed > path_limit + 64)
        return {};
    if (needed < local.size())
        return {local.data(), local.data() + needed};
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
    if (left.size() != right.size() || left.size() > path_limit + 64)
        return false;
    return CompareStringOrdinal(native(left).c_str(), static_cast<int>(left.size()), native(right).c_str(),
                                static_cast<int>(right.size()), TRUE) == CSTR_EQUAL;
}

text join(view path, view name) {
    text result(path);
    if (!name.empty() && !result.empty() && result.back() != u'\\')
        result += u'\\';
    result += name;
    return result;
}

directory_info Root::open_one(view path, id expected, bool *denied) const {
    handle folder(CreateFileW(native(path).c_str(), FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES, sharing, nullptr,
                              OPEN_EXISTING, directory_flags, nullptr));
    if (folder.get() == INVALID_HANDLE_VALUE) {
        if (denied)
            *denied = GetLastError() == ERROR_ACCESS_DENIED;
        return {};
    }
    FILE_BASIC_INFO basic{};
    FILE_ID_INFO info{};
    if (!GetFileInformationByHandleEx(folder.get(), FileBasicInfo, &basic, sizeof(basic)) ||
        !(basic.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) || (basic.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        !GetFileInformationByHandleEx(folder.get(), FileIdInfo, &info, sizeof(info)) ||
        (root_id && serial != info.VolumeSerialNumber))
        return {};
    const auto number = field<id>(info.FileId.Identifier, 0);
    if (!number || (expected && expected != number) || !same(final_path(folder.get()), path))
        return {};
    return {std::move(folder), number, basic, info};
}

directory_info Root::check(view relative, id expected, bool *denied, std::vector<directory_info> *parents) {
    const auto path = join(base, relative);
    if (path.size() > path_limit || !path.starts_with(guid) || !valid_relative(relative))
        return {};
    auto length = guid.size();
    for (;;) {
        const auto start = timer::now();
        auto folder = open_one(view(path).substr(0, length), length == path.size() ? expected : 0, denied);
        access_time += timer::now() - start;
        if (!folder.file || (root_id && length == base.size() && folder.number != root_id))
            return {};
        if (length == path.size())
            return folder;
        if (parents)
            parents->push_back(std::move(folder));
        const auto next = path.find(u'\\', length + 1);
        length = next == text::npos ? path.size() : next;
    }
}

bool Root::bind(view path) {
    if (path.size() < 3 || path.size() > path_limit || path[1] != u':' || path[2] != u'\\' ||
        !((u'A' <= path[0] && path[0] <= u'Z') || (u'a' <= path[0] && path[0] <= u'z')) ||
        !valid_relative(path.substr(3)))
        return false;
    drive = path.substr(0, 3);
    const auto local = native(drive);
    wchar_t name[MAX_PATH]{};
    wchar_t type[32]{};
    if (GetDriveTypeW(local.c_str()) != DRIVE_FIXED ||
        !GetVolumeNameForVolumeMountPointW(local.c_str(), name, MAX_PATH) ||
        !GetVolumeInformationW(name, nullptr, 0, nullptr, nullptr, nullptr, type, std::size(type)) ||
        _wcsicmp(type, L"NTFS") != 0)
        return false;
    guid.assign(name, name + std::wcslen(name));
    base = guid;
    base += path.substr(3);
    auto root = check({}, 0);
    if (!root.file)
        return false;
    root_id = root.number;
    root_created = root.basic.CreationTime.QuadPart;
    serial = root.identity.VolumeSerialNumber;
    return true;
}

bool Root::still_bound() {
    wchar_t name[MAX_PATH]{};
    const auto root = check({}, root_id);
    return root.file && static_cast<id>(root.basic.CreationTime.QuadPart) == root_created &&
           GetVolumeNameForVolumeMountPointW(native(drive).c_str(), name, MAX_PATH) &&
           same(guid, text(name, name + std::wcslen(name)));
}

namespace {
struct edge {
    text name;
    FILE_ID_128 identity;
    LONGLONG created;
};

struct branch {
    text path;
    directory_info opened;
    std::vector<edge> children{};
    std::size_t next = 0;
};

// One traversal runs under a single caller's token. Retain directory handles on the active path
// so checking a child does not require opening the same ancestors again for every entry.
class Measurement final : private Root {
    const id generation;
    const std::uint32_t packet_size;
    const service_pipe::cancellation &stop;
    const emit_packet &send;
    bytes buffer = bytes(frame_limit);
    Writer packet;
    Writer rows;
    timer::duration listing_time{};
    std::vector<directory_info> ancestors;
    std::vector<branch> stack;
    std::unordered_set<id> visited;
    std::size_t examined = 0, files = 0, children = 0, path_units = 0;
    std::size_t transferred = 0;

    Writer header(status code) const {
        Writer output;
        output.header(static_cast<std::uint32_t>(code));
        output.wide(generation);
        return output;
    }

    bool flush() {
        if (packet.buffer().empty())
            return true;
        transferred += packet.buffer().size() + 4;
        if (transferred > transfer_limit || stop() || !send(packet.buffer()))
            return false;
        packet.clear();
        return true;
    }

    bool pack(const Writer &record) {
        const auto size = record.buffer().size() + 4;
        if (size + 20 > packet_size)
            return false;
        if (packet.buffer().size() + size > packet_size && !flush())
            return false;
        if (packet.buffer().empty()) {
            packet.header(static_cast<std::uint32_t>(status::packed));
            packet.wide(generation);
        }
        packet.binary(record.buffer());
        return true;
    }

    bool accessible() {
        // Keep delete sharing enabled. A changed ancestor (rename, ACL update or replacement)
        // requires a fresh check with the same caller and the original directory identity.
        bool changed = false;
        const auto verify = [&](directory_info &folder) {
            FILE_BASIC_INFO now{};
            if (!GetFileInformationByHandleEx(folder.file.get(), FileBasicInfo, &now, sizeof(now)) ||
                now.CreationTime.QuadPart != folder.basic.CreationTime.QuadPart ||
                (now.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                return false;
            if (now.ChangeTime.QuadPart != folder.basic.ChangeTime.QuadPart) {
                changed = true;
                folder.basic = now;
            }
            return true;
        };
        for (auto &parent : ancestors)
            if (!verify(parent))
                return false;
        for (auto &folder : stack)
            if (!verify(folder.opened))
                return false;
        if (!changed)
            return true;
        const auto &current = stack.back();
        std::vector<directory_info> fresh;
        if (!check(current.path, current.opened.number, nullptr, &fresh).file ||
            fresh.size() != ancestors.size() + stack.size() - 1)
            return false;
        for (std::size_t i = 0; i < fresh.size(); ++i) {
            const auto &held = i < ancestors.size() ? ancestors[i] : stack[i - ancestors.size()].opened;
            if (held.number != fresh[i].number ||
                held.basic.CreationTime.QuadPart != fresh[i].basic.CreationTime.QuadPart)
                return false;
        }
        return true;
    }

    bool gap() {
        if (!accessible())
            return false;
        auto message = header(status::gap);
        message.text(stack.back().path);
        return pack(message);
    }

    bool list() {
        auto &folder = stack.back();
        const auto original_change = folder.opened.basic.ChangeTime.QuadPart;
        const auto handle = folder.opened.file.get();
        FILE_STANDARD_INFO info{};
        if (!GetFileInformationByHandleEx(handle, FileStandardInfo, &info, sizeof(info)) ||
            info.AllocationSize.QuadPart < 0 || !info.Directory || info.DeletePending)
            return false;
        const auto parent = stack.size() == 1 ? 0 : stack[stack.size() - 2].opened.number;
        std::uint32_t skipped = 0;
        bool empty = true;
        rows.clear();
        const auto publish = [&](bool last) {
            const auto checked = timer::now();
            if (!accessible())
                return false;
            access_time += timer::now() - checked;
            auto record = header(status::batch);
            record.text(folder.path);
            record.wide(folder.opened.number);
            record.wide(parent);
            record.number(folder.opened.basic.FileAttributes);
            record.wide(folder.opened.basic.CreationTime.QuadPart);
            record.wide(folder.opened.basic.LastWriteTime.QuadPart);
            const auto &identity = folder.opened.identity;
            static_assert(sizeof(identity) == 24);
            record.binary({reinterpret_cast<const std::uint8_t *>(&identity), sizeof(identity)});
            record.wide(info.AllocationSize.QuadPart);
            if (last && folder.opened.basic.ChangeTime.QuadPart != original_change) {
                ++skipped;
                empty = false;
            }
            record.number(empty);
            record.number(skipped);
            record.binary(rows.buffer());
            skipped = 0;
            rows.clear();
            return pack(record);
        };
        const auto accept = [&](const FILE_ID_EXTD_DIR_INFO &entry, text name) {
            empty = false;
            if (++examined > examined_limit)
                return false;
            const auto object = field<id>(entry.FileId.Identifier, 0);
            const auto flags = entry.FileAttributes;
            if (!valid_name(name) || !object || (flags & FILE_ATTRIBUTE_REPARSE_POINT) ||
                base.size() + folder.path.size() + name.size() + 2 > path_limit) {
                ++skipped;
                return true;
            }
            path_units += name.size() + ((flags & FILE_ATTRIBUTE_DIRECTORY) ? folder.path.size() : 0);
            if (path_units > 128 * 1024 * 1024)
                return false;
            if (flags & FILE_ATTRIBUTE_DIRECTORY) {
                if (!fits_snapshot(files, ++children))
                    return false;
                folder.children.push_back({std::move(name), entry.FileId, entry.CreationTime.QuadPart});
                return true;
            }
            if (entry.EndOfFile.QuadPart < 0 || entry.AllocationSize.QuadPart < 0 || entry.ChangeTime.QuadPart < 0 ||
                entry.LastWriteTime.QuadPart < 0) {
                ++skipped;
                return true;
            }
            if (!fits_snapshot(++files, children))
                return false;
            if (rows.buffer().size() + (folder.path.size() + name.size()) * 2 + 208 > packet_size &&
                (rows.buffer().empty() || !publish(false)))
                return false;
            rows.text(name);
            rows.wide(object);
            rows.number(flags);
            rows.wide(entry.EndOfFile.QuadPart);
            rows.wide(entry.CreationTime.QuadPart);
            rows.wide(entry.LastWriteTime.QuadPart);
            rows.wide(entry.ChangeTime.QuadPart);
            rows.wide(field<id>(entry.FileId.Identifier, 8));
            rows.wide(entry.AllocationSize.QuadPart);
            return true;
        };
        while (!stop()) {
            const auto start = timer::now();
            const auto result = GetFileInformationByHandleEx(handle, FileIdExtdDirectoryInfo, buffer.data(),
                                                             static_cast<DWORD>(buffer.size()));
            const auto error = result ? ERROR_SUCCESS : GetLastError();
            listing_time += timer::now() - start;
            if (!result)
                return error == ERROR_NO_MORE_FILES && publish(true);
            if (!parse_page(buffer, accept))
                return false;
        }
        return false;
    }

public:
    Measurement(id tag, std::uint32_t limit, const service_pipe::cancellation &cancelled, const emit_packet &writer)
        : generation(tag), packet_size(limit), stop(cancelled), send(writer) {}

    bool run(view root) {
        if (!stop || !send || packet_size < 4096 || packet_size > frame_limit || stop() ||
            std::count(root.begin(), root.end(), u'\\') > 512 || !bind(root))
            return false;
        auto opened = check({}, root_id, nullptr, &ancestors);
        if (!opened.file || static_cast<id>(opened.basic.CreationTime.QuadPart) != root_created)
            return false;
        stack.push_back({{}, std::move(opened)});
        visited.insert(root_id);
        if (!list())
            return false;
        while (!stack.empty()) {
            if (stop())
                return false;
            auto &parent = stack.back();
            if (parent.next == parent.children.size()) {
                stack.pop_back();
                continue;
            }
            const auto &child = parent.children[parent.next++];
            const auto number = field<id>(child.identity.Identifier, 0);
            auto relative = join(parent.path, child.name);
            const auto start = timer::now();
            auto folder = open_one(join(base, relative), number, nullptr);
            access_time += timer::now() - start;
            if (!folder.file || folder.basic.CreationTime.QuadPart != child.created ||
                std::memcmp(&folder.identity.FileId, &child.identity, sizeof(child.identity)) ||
                !visited.insert(number).second) {
                if (!gap())
                    return false;
                continue;
            }
            if (stack.size() >= 512)
                return false;
            stack.push_back({std::move(relative), std::move(folder)});
            if (!list())
                return false;
        }
        if (stop() || !still_bound() || !flush())
            return false;
        auto done = header(status::measured);
        done.wide(visited.size());
        done.wide(files);
        done.wide(std::chrono::duration_cast<std::chrono::milliseconds>(listing_time).count());
        done.wide(std::chrono::duration_cast<std::chrono::milliseconds>(access_time).count());
        done.wide(0);
        return send(done.buffer());
    }
};
}

bool measure(view root, id generation, std::uint32_t packet_size, const service_pipe::cancellation &stop,
             const emit_packet &send) {
    return Measurement(generation, packet_size, stop, send).run(root);
}
}
