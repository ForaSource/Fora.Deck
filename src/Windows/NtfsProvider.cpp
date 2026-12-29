#include <windows.h>

#include <deque>
#include <mutex>

#include "NtfsProvider.h"
#include "VolumeJournal.h"

namespace ntfs_provider {
namespace {
using namespace service_protocol;
using namespace volume_journal;
using namespace ntfs_records;

constexpr std::size_t maximum_path_units = 128 * 1024 * 1024;

struct query {
    purpose selection{};
    id generation = 0;
    std::uint32_t depth = 0;
    std::uint32_t packet_size = 0;
    text root;
    std::vector<text> exclusions;
    bytes cursor;

    bool read(operation command, Reader &input) {
        selection = static_cast<purpose>(input.number());
        generation = input.wide();
        depth = input.number();
        packet_size = input.number();
        root = input.text();
        const auto count = input.number();
        if ((selection != purpose::names && selection != purpose::space) || (depth != recursive && depth > 512) ||
            packet_size < 4096 || packet_size > frame_limit || count > 256 || root.size() < 3 || root[1] != u':' ||
            root[2] != u'\\' || !((u'A' <= root[0] && root[0] <= u'Z') || (u'a' <= root[0] && root[0] <= u'z')) ||
            !valid_relative(view(root).substr(3)))
            return false;
        for (std::uint32_t i = 0; i < count; ++i) {
            auto excluded = input.text();
            if (excluded.empty() || !valid_relative(excluded))
                return false;
            exclusions.push_back(std::move(excluded));
        }
        const auto data = input.binary(cursor_limit);
        cursor.assign(data.begin(), data.end());
        return input.done() && (command == operation::changes) == !cursor.empty();
    }

    bool excluded(view relative) const {
        for (const auto &path : exclusions) {
            if (relative.size() >= path.size() && (relative.size() == path.size() || relative[path.size()] == u'\\') &&
                same(relative.substr(0, path.size()), path))
                return true;
        }
        if (selection == purpose::names) {
            constexpr view prefix = u".foradeck-index-";
            while (!relative.empty()) {
                if (same(relative.substr(0, prefix.size()), prefix))
                    return true;
                const auto separator = relative.find(u'\\');
                if (separator == view::npos)
                    break;
                relative.remove_prefix(separator + 1);
            }
        }
        return false;
    }
};

struct task {
    text relative;
    id object;
    id parent;
    std::uint32_t level;
    bool from_mft = false;
};

struct directory_info {
    handle file;
    id number = 0;
    FILE_BASIC_INFO basic{};
};

text join(view path, view name) {
    text result(path);
    if (!name.empty() && !result.empty() && result.back() != u'\\')
        result += u'\\';
    result += name;
    return result;
}

class Request {
    const query &scope;
    service_pipe::Connection &channel;
    Volume volume;
    text guid;
    text base;
    id root_id = 0;
    id root_created = 0;
    id serial = 0;
    bytes sid;
    std::size_t examined = 0;
    std::size_t files = 0;
    std::size_t children = 0;
    std::size_t path_units = 0;
    bytes buffer = bytes(64 * 1024);
    using timer = service_pipe::clock_type;
    timer::duration listing_time{};
    timer::duration access_time{};
    timer::duration refinement_time{};

    // The thread impersonates the connected client. Check all ancestors rather than relying
    // on traverse privilege, and never cross a reparse point or a substituted volume.
    directory_info directory_at(view relative, id expected, bool *denied) const {
        const auto path = join(base, relative);
        if (path.size() > path_limit || !path.starts_with(guid) || !valid_relative(relative))
            return {};
        auto length = guid.size();
        for (;;) {
            const auto part = path.substr(0, length);
            handle folder(CreateFileW(native(part).c_str(), FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES, sharing,
                                      nullptr, OPEN_EXISTING, directory_flags, nullptr));
            if (folder.get() == INVALID_HANDLE_VALUE) {
                if (denied)
                    *denied = GetLastError() == ERROR_ACCESS_DENIED;
                return {};
            }
            const auto number = file_number(folder.get());
            if (!number || !same(final_path(folder.get()), part))
                return {};
            if (root_id && length == base.size() && number != root_id)
                return {};
            if (length == path.size()) {
                FILE_BASIC_INFO basic{};
                if ((expected && expected != number) ||
                    !GetFileInformationByHandleEx(folder.get(), FileBasicInfo, &basic, sizeof(basic)))
                    return {};
                return {std::move(folder), number, basic};
            }
            const auto next = path.find(u'\\', length + 1);
            length = next == text::npos ? path.size() : next;
        }
    }

    directory_info check(view path, id expected, bool *denied = nullptr) {
        const auto start = timer::now();
        auto result = directory_at(path, expected, denied);
        access_time += timer::now() - start;
        return result;
    }

    bool bind() {
        const auto drive = native(view(scope.root).substr(0, 3));
        wchar_t name[MAX_PATH]{};
        wchar_t type[32]{};
        if (GetDriveTypeW(drive.c_str()) != DRIVE_FIXED ||
            !GetVolumeNameForVolumeMountPointW(drive.c_str(), name, MAX_PATH) ||
            !GetVolumeInformationW(name, nullptr, 0, nullptr, nullptr, nullptr, type, std::size(type)) ||
            _wcsicmp(type, L"NTFS") != 0)
            return false;
        guid.assign(name, name + std::wcslen(name));
        base = guid + scope.root.substr(3);
        auto root = check({}, 0);
        FILE_ID_INFO info{};
        if (!root.file || !GetFileInformationByHandleEx(root.file.get(), FileIdInfo, &info, sizeof(info)) ||
            !volume.open(guid))
            return false;
        root_id = root.number;
        root_created = root.basic.CreationTime.QuadPart;
        serial = info.VolumeSerialNumber;
        sid = volume.client_sid();
        return !sid.empty();
    }

    bool still_bound() {
        wchar_t name[MAX_PATH]{};
        const auto drive = native(view(scope.root).substr(0, 3));
        auto root = check({}, root_id);
        return root.file && static_cast<id>(root.basic.CreationTime.QuadPart) == root_created &&
               GetVolumeNameForVolumeMountPointW(drive.c_str(), name, MAX_PATH) &&
               same(guid, text(name, name + std::wcslen(name)));
    }

    Writer header(status state) const {
        Writer output;
        output.header(static_cast<std::uint32_t>(state));
        output.wide(scope.generation);
        return output;
    }

    bool gap(view parent) {
        if (!check(parent, 0).file)
            return false;
        auto output = header(status::gap);
        output.text(parent);
        return channel.send(output.buffer());
    }

    bool send(const task &folder, const Writer &rows, bool empty, std::uint32_t skipped) {
        const auto verified = check(folder.relative, folder.object);
        if (!verified.file)
            return false;
        auto output = header(status::batch);
        output.text(folder.relative);
        output.wide(verified.number);
        output.wide(folder.parent);
        output.number(verified.basic.FileAttributes);
        output.wide(verified.basic.CreationTime.QuadPart);
        output.wide(verified.basic.LastWriteTime.QuadPart);
        output.number(empty ? 1 : 0);
        output.number(skipped);
        output.binary(rows.buffer());
        return channel.send(output.buffer());
    }

    // A directory listing supplies names, dates and logical lengths, but neither an authoritative
    // hard-link count nor the allocated size of a sparse or compressed stream. Reopen ordinary
    // files as the caller, preserving the exact FILE_ID_INFO representation used by ArchiveStorage.
    bool append(Writer &items, const text &name, const text &relative, const FILE_ID_BOTH_DIR_INFO &entry) {
        const auto object = static_cast<id>(entry.FileId.QuadPart);
        auto size = entry.EndOfFile.QuadPart;
        auto created = entry.CreationTime.QuadPart;
        auto modified = entry.LastWriteTime.QuadPart;
        auto changed = entry.ChangeTime.QuadPart;
        FILE_ID_INFO identity{};
        FILE_STANDARD_INFO info{};
        bool confirmed = false;
        if (scope.selection == purpose::space) {
            const auto start = timer::now();
            handle file(CreateFileW(native(join(base, relative)).c_str(), FILE_READ_ATTRIBUTES, sharing, nullptr,
                                    OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
            FILE_BASIC_INFO basic{};
            if (file.get() == INVALID_HANDLE_VALUE ||
                !GetFileInformationByHandleEx(file.get(), FileBasicInfo, &basic, sizeof(basic)) ||
                !GetFileInformationByHandleEx(file.get(), FileStandardInfo, &info, sizeof(info)) || info.Directory ||
                info.DeletePending || (basic.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                return false;
            if (GetFileInformationByHandleEx(file.get(), FileIdInfo, &identity, sizeof(identity))) {
                id observed = 0;
                std::memcpy(&observed, identity.FileId.Identifier, sizeof(observed));
                if (identity.VolumeSerialNumber != serial || observed != object)
                    return false;
                confirmed = info.NumberOfLinks && info.AllocationSize.QuadPart >= 0 &&
                            !(basic.FileAttributes & (FILE_ATTRIBUTE_COMPRESSED | FILE_ATTRIBUTE_SPARSE_FILE));
            }
            size = info.EndOfFile.QuadPart;
            created = basic.CreationTime.QuadPart;
            modified = basic.LastWriteTime.QuadPart;
            changed = basic.ChangeTime.QuadPart;
            refinement_time += timer::now() - start;
        }
        if (size < 0 || changed < 0 || modified < 0)
            return false;
        items.text(name);
        items.wide(object);
        items.number(entry.FileAttributes);
        items.wide(size);
        items.wide(created);
        items.wide(modified);
        items.wide(changed);
        if (scope.selection == purpose::space) {
            if (confirmed) {
                static_assert(sizeof(identity) == 24);
                items.binary({reinterpret_cast<const std::uint8_t *>(&identity), sizeof(identity)});
                items.wide(info.AllocationSize.QuadPart);
                items.number(info.NumberOfLinks);
            } else
                items.number(0);
        }
        return true;
    }

    bool list(const task &folder, const folders &tree, bool descend, std::deque<task> &pending) {
        auto opened = check(folder.relative, folder.object);
        if (!opened.file) {
            const auto last = folder.relative.rfind(u'\\');
            return !folder.relative.empty() && gap(last == text::npos ? view{} : view(folder.relative).substr(0, last));
        }
        Writer items;
        bool empty = true;
        std::uint32_t skipped = 0;
        while (!channel.disconnected()) {
            const auto started = timer::now();
            const auto listed = GetFileInformationByHandleEx(opened.file.get(), FileIdBothDirectoryInfo, buffer.data(),
                                                             static_cast<DWORD>(buffer.size()));
            const auto error = listed ? ERROR_SUCCESS : GetLastError();
            listing_time += timer::now() - started;
            if (!listed)
                return error == ERROR_NO_MORE_FILES && send(folder, items, empty, skipped);
            std::size_t offset = 0;
            for (;;) {
                constexpr auto fixed = offsetof(FILE_ID_BOTH_DIR_INFO, FileName);
                if (offset > buffer.size() - fixed)
                    return false;
                FILE_ID_BOTH_DIR_INFO info{};
                std::memcpy(&info, buffer.data() + offset, fixed);
                const auto length = info.NextEntryOffset ? info.NextEntryOffset : buffer.size() - offset;
                if (length < fixed || length > buffer.size() - offset || (info.NextEntryOffset & 7) ||
                    info.FileNameLength > length - fixed || !info.FileNameLength || (info.FileNameLength & 1) ||
                    info.FileNameLength > 510)
                    return false;
                text name(info.FileNameLength / 2, 0);
                std::memcpy(name.data(), buffer.data() + offset + fixed, info.FileNameLength);
                if (name != u"." && name != u"..") {
                    empty = false;
                    auto relative = join(folder.relative, name);
                    // File names are sent relative to the containing directory, whose path is budgeted once.
                    path_units += (info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? relative.size() : name.size();
                    if (++examined > examined_limit || path_units > maximum_path_units ||
                        relative.size() + scope.root.size() + 1 > path_limit)
                        return false;
                    const auto number = static_cast<id>(info.FileId.QuadPart);
                    if (!scope.excluded(relative)) {
                        if (!valid_name(name) || !number || (info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                            if (scope.selection == purpose::space ||
                                !(info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                                ++skipped;
                        } else if (info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                            if (descend && folder.level < scope.depth) {
                                if (!fits_snapshot(files, ++children))
                                    return false;
                                // The live listing fills any MFT gap, including an entry created during enumeration.
                                const auto hint = tree.find(number);
                                const bool indexed = folder.from_mft && hint != tree.end() &&
                                                     hint->second.parent == opened.number && hint->second.name == name;
                                // Keep only the reference for a confirmed MFT edge. Resolve its path when
                                // visiting the directory, instead of keeping a full path for every descendant.
                                pending.push_back({indexed ? text{} : std::move(relative), number, opened.number,
                                                   folder.level + 1, indexed});
                            }
                        } else if (scope.selection == purpose::space ||
                                   !(info.FileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM |
                                                            FILE_ATTRIBUTE_TEMPORARY | FILE_ATTRIBUTE_OFFLINE))) {
                            if (items.buffer().size() + (folder.relative.size() + name.size()) * 2 + 192 >
                                scope.packet_size) {
                                if (items.buffer().empty() || !send(folder, items, false, skipped))
                                    return false;
                                items = {};
                                skipped = 0;
                            }
                            if (!append(items, name, relative, info))
                                ++skipped;
                            else if (!fits_snapshot(++files, children))
                                return false;
                        }
                    }
                }
                if (!info.NextEntryOffset)
                    break;
                offset += length;
            }
        }
        return false;
    }

    bool walk(task first, bool descend, const folders &tree) {
        std::deque<task> pending;
        pending.push_back(std::move(first));
        std::unordered_set<id> visited;
        while (!pending.empty() && !channel.disconnected()) {
            auto next = std::move(pending.front());
            pending.pop_front();
            if (next.from_mft && next.object != root_id) {
                auto path = resolve(tree, root_id, next.object);
                if (!path)
                    return false;
                next.relative = std::move(*path);
            }
            if (!visited.insert(next.object).second || !list(next, tree, descend, pending))
                return false;
        }
        return pending.empty();
    }

    bool reconcile(const Changes &changes, bool replace) {
        const auto parents = changes.parents();
        if (!parents)
            return false;
        struct update {
            task folder;
            bool recursive;
        };
        std::vector<update> updates;
        std::unordered_set<id> requested;
        std::size_t length = 0;
        const auto prefix = base.back() == u'\\' ? base : base + u'\\';
        const auto add_target = [&](const text &path, id number, bool recursive_change) {
            if (path.empty())
                return false;
            if (!same(path, base) &&
                (path.size() <= prefix.size() || !same(view(path).substr(0, prefix.size()), prefix)))
                return true;
            const auto relative = path.size() == base.size() ? text{} : path.substr(prefix.size());
            const auto level =
                relative.empty() ? 0u : static_cast<unsigned>(std::count(relative.begin(), relative.end(), u'\\')) + 1;
            if (level > scope.depth || scope.excluded(relative))
                return true;
            if (!valid_relative(relative))
                return false;
            if (!number) {
                bool denied = false;
                const auto folder = check(relative, 0, &denied);
                if (!folder.file)
                    return denied && !relative.empty();
                number = folder.number;
            }
            if (!requested.insert(number).second)
                return true;
            length += relative.size();
            if (length > 4 * 1024 * 1024 || requested.size() > folder_limit)
                return false;
            updates.push_back({{relative, number, 0, level}, recursive_change});
            return true;
        };
        for (const auto &[number, recursive_change] : *parents)
            if (channel.disconnected() || !add_target(volume.current_directory(number), number, recursive_change))
                return false;
        const auto started = timer::now();
        for (const auto number : changes.writes()) {
            if (channel.disconnected())
                return false;
            const auto aliases = volume.linked_parents(number, guid);
            if (!aliases)
                return false;
            for (const auto &parent : *aliases)
                if (!add_target(parent, 0, false))
                    return false;
        }
        refinement_time += timer::now() - started;
        std::ranges::sort(updates, {}, [](const update &change) { return change.folder.level; });
        std::unordered_set<text> refreshed;
        examined = 0;
        files = children = 0;
        path_units = 0;
        for (const auto &[folder, recursive_change] : updates) {
            if (channel.disconnected())
                return false;
            const auto &relative = folder.relative;
            const auto number = folder.object;
            bool covered = refreshed.contains(text{});
            for (auto i = relative.find(u'\\'); !covered && i != text::npos; i = relative.find(u'\\', i + 1))
                covered = refreshed.contains(relative.substr(0, i));
            if (covered)
                continue;
            bool denied = false;
            if (!check(relative, number, &denied).file) {
                // Changes to the ACL or a directory move also dirty its parent. Do not reveal
                // activity in an inaccessible descendant, or treat a failed identity check as access denial.
                if (denied && number != root_id)
                    continue;
                return false;
            }
            auto output = header(status::dirty);
            output.text(relative);
            output.number(recursive_change);
            if (!channel.send(output.buffer()))
                return false;
            if (replace && !walk(folder, recursive_change, {}))
                return false;
            if (recursive_change)
                refreshed.insert(relative);
        }
        return true;
    }

public:
    Request(const query &request, service_pipe::Connection &connection)
        : scope(request), channel(connection), volume(connection) {}

    bool execute(operation command) {
        if (!bind())
            return channel.reply(status::denied);
        const auto snapshot = command == operation::snapshot;
        // Bound memory when several local clients request the same volume at once.
        static std::array<std::timed_mutex, 32> scans;
        std::unique_lock lock(scans[serial % scans.size()], std::defer_lock);
        if (snapshot)
            while (!lock.try_lock_for(std::chrono::milliseconds(50)))
                if (channel.disconnected())
                    return false;
        const journal_key key{scope.selection, scope.depth, sid, guid, serial, root_id, root_created};
        const auto before = volume.window();
        if (!before)
            return false;
        auto start = snapshot ? std::optional<id>{before->next} : key.resume(scope.cursor, *before);
        if (!start)
            return false;
        if (snapshot) {
            // A subfolder does not justify enumerating the entire volume. A drive-wide request
            // can use the MFT, then confirm the live names and all hard links as the caller.
            const auto started = timer::now();
            auto tree =
                base == guid && scope.depth == recursive ? volume.enumerate() : std::optional<folders>{folders{}};
            listing_time += timer::now() - started;
            if (!tree || !walk({{}, root_id, 0, 0, !tree->empty()}, true, *tree))
                return false;
        }
        const auto end = volume.window();
        if (!end || !end->accepts(before->journal, *start))
            return false;
        const auto dirty = volume.read_changes(*start, *end);
        if (!dirty || !reconcile(*dirty, snapshot))
            return false;
        const auto live = volume.window();
        if (!live || !live->accepts(end->journal, end->next) || !still_bound())
            return false;
        auto output = header(status::complete);
        output.binary(key.encode(*end));
        for (const auto elapsed : {listing_time, access_time, refinement_time})
            output.wide(std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count());
        return channel.send(output.buffer());
    }
};
}

bool process(operation command, Reader &input, service_pipe::Connection &channel) {
    query scope;
    if (!scope.read(command, input))
        return channel.reply(status::denied);
    Request request(scope, channel);
    return request.execute(command) || (!channel.disconnected() && channel.reply(status::retry));
}
}
