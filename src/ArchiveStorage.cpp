#include <cerrno>
#include <limits>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QFileInfo>
#include <QScopeGuard>
#include <QStorageInfo>
#include <QUuid>

#include "ArchiveStorage.h"
#include "FileManager.h"
#include "PathHelpers.h"
#ifdef Q_OS_WIN
#include <windows.h>
#include <fcntl.h>

#include <io.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#endif

namespace archive {
namespace {
constexpr int block_size = 512 * 1024;

bool inside(const QString &root, const QString &path) {
    const auto key = normalized_path(root);
    const auto name = normalized_path(path);
    return key == name || name.startsWith(key.endsWith('/') ? key : key + '/');
}

#ifdef Q_OS_WIN
HANDLE handle(QFile &file) {
    return reinterpret_cast<HANDLE>(_get_osfhandle(file.handle()));
}

revision attributes(HANDLE file, bool directory, storage::space_info *space = nullptr, qint64 *created_ns = nullptr) {
    FILE_STANDARD_INFO info{};
    FILE_BASIC_INFO basic{};
    if (file == INVALID_HANDLE_VALUE || !GetFileInformationByHandleEx(file, FileStandardInfo, &info, sizeof(info)) ||
        !GetFileInformationByHandleEx(file, FileBasicInfo, &basic, sizeof(basic)) ||
        bool(info.Directory) != directory || info.DeletePending ||
        (basic.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
        return {};
    FILE_ID_INFO id{};
    QByteArray identity;
    if (GetFileInformationByHandleEx(file, FileIdInfo, &id, sizeof(id))) {
        identity = QByteArray(reinterpret_cast<const char *>(&id), sizeof(id));
        if (space)
            space->device = identity.first(sizeof(id.VolumeSerialNumber));
    } else {
        // Some removable filesystems expose the older 64-bit index only.
        BY_HANDLE_FILE_INFORMATION legacy{};
        if (!GetFileInformationByHandle(file, &legacy))
            return {};
        const DWORD fields[] = {legacy.dwVolumeSerialNumber, legacy.nFileIndexHigh, legacy.nFileIndexLow};
        identity = QByteArray(reinterpret_cast<const char *>(fields), sizeof(fields));
        if (space)
            space->device = identity.first(sizeof(legacy.dwVolumeSerialNumber));
    }
    if (created_ns) {
        constexpr qint64 unix_epoch = 116444736000000000LL;
        const auto ticks = basic.CreationTime.QuadPart;
        if (ticks > unix_epoch && ticks - unix_epoch <= std::numeric_limits<qint64>::max() / 100)
            *created_ns = (ticks - unix_epoch) * 100;
    }
    if (space) {
        space->allocated = info.AllocationSize.QuadPart;
        if (!directory && (basic.FileAttributes & (FILE_ATTRIBUTE_COMPRESSED | FILE_ATTRIBUTE_SPARSE_FILE))) {
            // Sparse ranges and compressed units can be much smaller than the allocation size.
            FILE_COMPRESSION_INFO compressed{};
            if (!GetFileInformationByHandleEx(file, FileCompressionInfo, &compressed, sizeof(compressed)))
                return {};
            space->allocated = compressed.CompressedFileSize.QuadPart;
        }
        space->links = info.NumberOfLinks;
        // Windows file times are 100 ns ticks since 1601.
        space->modified = basic.LastWriteTime.QuadPart / 10000 - 11644473600000LL;
        space->created = basic.CreationTime.QuadPart / 10000 - 11644473600000LL;
    }
    return {identity,
            QByteArray::number(basic.ChangeTime.QuadPart) + '/' + QByteArray::number(basic.LastWriteTime.QuadPart),
            info.EndOfFile.QuadPart};
}

revision inspect(const QString &path, bool directory, storage::space_info *space = nullptr,
                 qint64 *created_ns = nullptr, bool require_listing = false) {
    const auto native = QDir::toNativeSeparators(path).toStdWString();
    const auto access = FILE_READ_ATTRIBUTES | (require_listing ? FILE_LIST_DIRECTORY : 0);
    const auto file =
        CreateFileW(native.c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                    OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    if (file == INVALID_HANDLE_VALUE)
        return {};
    const auto close = qScopeGuard([&] { CloseHandle(file); });
    return attributes(file, directory, space, created_ns);
}

revision opened(QFile &file) {
    return attributes(handle(file), false);
}
#else
revision attributes(const struct stat &info, bool directory, storage::space_info *space = nullptr) {
    if (directory ? !S_ISDIR(info.st_mode) : !S_ISREG(info.st_mode))
        return {};
    const auto bytes = [](auto value) { return QByteArray(reinterpret_cast<const char *>(&value), sizeof(value)); };
    if (space) {
        if (info.st_blocks < 0 || info.st_blocks > std::numeric_limits<qint64>::max() / 512)
            return {};
        space->device = bytes(info.st_dev);
        space->allocated = info.st_blocks * 512;
        space->links = static_cast<qint64>(info.st_nlink);
        if (info.st_mtim.tv_sec > (std::numeric_limits<qint64>::max() - 999) / 1000 ||
            info.st_mtim.tv_sec < std::numeric_limits<qint64>::min() / 1000)
            return {};
        space->modified = info.st_mtim.tv_sec * 1000 + info.st_mtim.tv_nsec / 1000000;
    }
    return {bytes(info.st_dev) + bytes(info.st_ino),
            bytes(info.st_mtim.tv_sec) + bytes(info.st_mtim.tv_nsec) + bytes(info.st_ctim.tv_sec) +
                bytes(info.st_ctim.tv_nsec),
            info.st_size};
}

revision inspect(const QString &path, bool directory, storage::space_info *space = nullptr,
                 qint64 *created_ns = nullptr) {
    const auto native = QFile::encodeName(path);
    struct stat info {};
    if (::lstat(native.constData(), &info) != 0)
        return {};
    if (created_ns) {
#ifdef STATX_BTIME
        // Qt timestamps have millisecond resolution. An empty directory can be recreated
        // within one millisecond, so retain the native birth time when available.
        struct statx stamp {};
        if (::statx(AT_FDCWD, native.constData(), AT_SYMLINK_NOFOLLOW, STATX_INO | STATX_TYPE | STATX_BTIME, &stamp) ==
            0) {
            if (stamp.stx_ino != info.st_ino || makedev(stamp.stx_dev_major, stamp.stx_dev_minor) != info.st_dev ||
                !S_ISDIR(stamp.stx_mode))
                return {};
            const auto time = stamp.stx_btime;
            constexpr qint64 billion = 1000000000;
            if ((stamp.stx_mask & STATX_BTIME) && time.tv_sec >= 0 &&
                time.tv_sec <= (std::numeric_limits<qint64>::max() - time.tv_nsec) / billion)
                *created_ns = time.tv_sec * billion + time.tv_nsec;
        } else
#endif
        {
            const auto birth = QFileInfo(path).birthTime();
            if (birth.isValid() && birth.toMSecsSinceEpoch() > 0 &&
                birth.toMSecsSinceEpoch() <= std::numeric_limits<qint64>::max() / 1000000)
                *created_ns = birth.toMSecsSinceEpoch() * 1000000;
        }
    }
    return attributes(info, directory, space);
}

revision opened(QFile &file) {
    struct stat info {};
    return ::fstat(file.handle(), &info) == 0 ? attributes(info, false) : revision{};
}
#endif

bool ordinary_path(const QString &path) {
    if (path.isEmpty() || path.contains(QChar::Null) || !QFileInfo(path).isAbsolute() ||
        QDir::fromNativeSeparators(path).startsWith("//"))
        return false;
    const auto canonical = QFileInfo(path).canonicalFilePath();
    return !canonical.isEmpty() && normalized_path(canonical) == normalized_path(path);
}

// A random staging file is created next to the destination. Only our temporary name can be removed.
// Publishing must never replace a file which arrived between the preview and the final rename.
class StagedFile {
    QString temporary_path;
    QByteArray created;
    QFile file;
#ifdef Q_OS_WIN
    QVector<HANDLE> locks;
    QString destination;
#else
    int parent = -1;
    QByteArray temporary;
    QByteArray destination;
#endif

    static void clear_write_error() {
        errno = 0;
#ifdef Q_OS_WIN
        SetLastError(ERROR_SUCCESS);
#endif
    }

    bool write_failed() {
#ifdef Q_OS_WIN
        const auto error = GetLastError();
        no_space =
            error == ERROR_DISK_FULL || error == ERROR_HANDLE_DISK_FULL || (error == ERROR_SUCCESS && errno == ENOSPC);
#else
        no_space = errno == ENOSPC;
#endif
        return false;
    }

public:
    bool no_space = false;

    StagedFile() = default;
    Q_DISABLE_COPY_MOVE(StagedFile)
    ~StagedFile() {
        file.close();
#ifdef Q_OS_WIN
        if (!created.isEmpty() && inspect(temporary_path, false).identity == created)
            QFile::remove(temporary_path);
        for (auto directory : locks)
            CloseHandle(directory);
#else
        if (parent >= 0) {
            struct stat info {};
            if (!created.isEmpty() && ::fstatat(parent, temporary.constData(), &info, AT_SYMLINK_NOFOLLOW) == 0 &&
                attributes(info, false).identity == created)
                ::unlinkat(parent, temporary.constData(), 0);
            ::close(parent);
        }
#endif
    }

    bool prepare_directory(const folder &target, const QString &relative) {
        if (!available(target) || (!relative.isEmpty() && !storage::safe_relative(relative)))
            return false;
        const auto parts = relative.split('/', Qt::SkipEmptyParts);
#ifdef Q_OS_WIN
        auto directory = target.path;
        const auto lock_directory = [&] {
            auto guard = CreateFileW(QDir::toNativeSeparators(directory).toStdWString().c_str(), FILE_READ_ATTRIBUTES,
                                     FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                                     FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
            if (guard == INVALID_HANDLE_VALUE)
                return false;
            locks.append(guard);
            return attributes(guard, true).valid() && ordinary_path(directory) &&
                   FileManager::content_volume(directory) == target.volume;
        };
        if (!lock_directory() || attributes(locks.front(), true).identity != target.identity || !available(target))
            return false;
        for (qsizetype i = 0; i < parts.size(); ++i) {
            directory = QDir(directory).filePath(parts.at(i));
            if (!QFileInfo::exists(directory)) {
                clear_write_error();
                if (!QDir().mkdir(directory))
                    return write_failed();
            }
            if (!lock_directory())
                return false;
        }
#else
        constexpr int directory_flags = O_DIRECTORY | O_RDONLY | O_CLOEXEC | O_NOFOLLOW;
        parent = ::open(QFile::encodeName(target.path).constData(), directory_flags);
        struct stat root {};
        if (parent < 0 || ::fstat(parent, &root) != 0 || attributes(root, true).identity != target.identity ||
            !available(target))
            return false;
        for (qsizetype i = 0; i < parts.size(); ++i) {
            const auto part = QFile::encodeName(parts.at(i));
            if (::mkdirat(parent, part.constData(), 0700) != 0 && errno != EEXIST)
                return write_failed();
            const auto child = ::openat(parent, part.constData(), directory_flags);
            if (child < 0)
                return false;
            ::close(parent);
            parent = child;
            struct stat info {};
            if (::fstat(parent, &info) != 0 || info.st_dev != root.st_dev)
                return false;
        }
#endif
        return true;
    }

    bool create(const folder &target, const QString &relative) {
        const auto separator = relative.lastIndexOf('/');
        const auto parent_path = separator == -1 ? QString{} : relative.left(separator);
        if (!storage::free_path(target, relative) || !prepare_directory(target, parent_path))
            return false;
        const auto name = ".foradeck-part-" + QUuid::createUuid().toString(QUuid::WithoutBraces);
#ifdef Q_OS_WIN
        const auto directory = QDir(target.path).filePath(parent_path);
        destination = QDir(target.path).filePath(relative);
        file.setFileName(QDir(directory).filePath(name));
        clear_write_error();
        if (!file.open(QIODevice::WriteOnly | QIODevice::NewOnly))
            return write_failed();
        temporary_path = file.fileName();
        created = opened(file).identity;
        return !created.isEmpty();
#else
        destination = QFile::encodeName(relative.mid(separator + 1));
        const auto bytes = QFile::encodeName(name);
        const auto fd = ::openat(parent, bytes.constData(), O_WRONLY | O_CLOEXEC | O_NOFOLLOW | O_CREAT | O_EXCL, 0600);
        if (fd < 0)
            return write_failed();
        temporary = bytes;
        temporary_path = QDir(QDir(target.path).filePath(parent_path)).filePath(name);
        struct stat info {};
        if (::fstat(fd, &info) == 0)
            created = attributes(info, false).identity;
        if (created.isEmpty() || !file.open(fd, QIODevice::WriteOnly, QFileDevice::AutoCloseHandle)) {
            ::close(fd);
            return false;
        }
        return true;
#endif
    }

    bool write(const char *data, qint64 size) {
        clear_write_error();
        return file.write(data, size) == size || write_failed();
    }

    bool publish() {
        clear_write_error();
        if (!file.flush())
            return write_failed();
        if (!ordinary_path(temporary_path) || inspect(temporary_path, false).identity != created)
            return false;
#ifdef Q_OS_WIN
        if (!FlushFileBuffers(handle(file)))
            return write_failed();
        file.close();
        if (!MoveFileExW(QDir::toNativeSeparators(temporary_path).toStdWString().c_str(),
                         QDir::toNativeSeparators(destination).toStdWString().c_str(), MOVEFILE_WRITE_THROUGH))
            return write_failed();
        created.clear();
        return true;
#else
        if (::fsync(file.handle()) != 0)
            return write_failed();
        file.close();
        if (::syscall(SYS_renameat2, parent, temporary.constData(), parent, destination.constData(),
                      RENAME_NOREPLACE) != 0) {
            if ((errno != ENOSYS && errno != EINVAL && errno != EOPNOTSUPP) ||
                ::linkat(parent, temporary.constData(), parent, destination.constData(), 0) != 0)
                return write_failed();
            ::unlinkat(parent, temporary.constData(), 0);
        }
        created.clear();
        return ::fsync(parent) == 0 || write_failed();
#endif
    }
};

QByteArray stream(const QString &path, const revision &expected, const control &job, StagedFile *destination) {
    QFile input(path);
    if (!storage::open_current(input, expected))
        return {};
    QCryptographicHash hash(QCryptographicHash::Sha256);
    QByteArray buffer(block_size, Qt::Uninitialized);
    qint64 consumed = 0;
    while (consumed < expected.size) {
        if (job.stopped())
            return {};
        const auto bytes = input.read(buffer.data(), qMin<qint64>(buffer.size(), expected.size - consumed));
        if (bytes <= 0 || (destination && !destination->write(buffer.constData(), bytes)))
            return {};
        hash.addData(QByteArrayView(buffer.constData(), bytes));
        consumed += bytes;
        if (job.progress)
            job.progress(path, consumed);
    }
    return !job.stopped() && storage::unchanged(input, path, expected) ? hash.result() : QByteArray();
}
}

folder inspect_folder(const QString &path) {
    if (!ordinary_path(path))
        return {};
    const auto root = QDir::cleanPath(QDir::fromNativeSeparators(path));
    qint64 created_ns = 0;
    const auto metadata = inspect(root, true, nullptr, &created_ns);
    if (!metadata.valid())
        return {};
    return {root, FileManager::content_volume(root), metadata.identity, created_ns};
}

bool available(const folder &location) {
    return location.valid() && storage::same_location(location, inspect_folder(location.path));
}

bool same_content(const QString &first, const QString &second, const control &job) {
    const auto a = storage::inspect_file(first);
    const auto b = storage::inspect_file(second);
    return storage::identical(first, a, second, b, job);
}

namespace storage {
bool same_creation(const folder &expected, const folder &current) {
    // Older profiles only recorded the check time. Without a trusted observation
    // do not infer a folder's original creation time from whatever is there now.
    return expected.created_ns == current.created_ns ||
           (!expected.created_ns && current.created_ns > 0 && current.created_ns / 1000000 < expected.legacy_check_ms);
}

bool same_location(const folder &expected, const folder &current) {
    return expected.path == current.path && expected.volume == current.volume &&
           expected.identity == current.identity && same_creation(expected, current);
}

bool separate(const folder &source, const folder &target) {
    return source.valid() && target.valid() && source.identity != target.identity &&
           !inside(source.path, target.path) && !inside(target.path, source.path);
}

bool safe_relative(const QString &relative) {
    if (relative.isEmpty() || relative.size() > 32768 || !relative.isValidUtf16() || relative.startsWith('/') ||
        !QDir::isRelativePath(relative) || std::any_of(relative.cbegin(), relative.cend(), [](QChar c) {
            return c.unicode() < 32 || QStringLiteral("\\:*?\"<>|").contains(c);
        }))
        return false;
    const auto components = relative.split('/');
    for (const auto &part : components) {
        if (part.isEmpty() || part.endsWith('.') || part.endsWith(' ') || part.size() > 255)
            return false;
        const auto name = part.section('.', 0, 0).trimmed().toUpper();
        if (name == "CON" || name == "PRN" || name == "AUX" || name == "NUL" || name == "CONIN$" || name == "CONOUT$" ||
            (name.size() == 4 && (name.startsWith("COM") || name.startsWith("LPT")) &&
             (name.back().isDigit() || QStringLiteral("¹²³").contains(name.back()))))
            return false;
    }
    return true;
}

bool free_path(const folder &target, const QString &relative) {
    if (!target.valid() || !safe_relative(relative))
        return false;
    const auto parts = relative.split('/');
    auto path = target.path;
    for (qsizetype i = 0; i < parts.size(); ++i) {
        path = QDir(path).filePath(parts.at(i));
        const QFileInfo file(path);
        if (file.isSymbolicLink() || file.isJunction())
            return false;
        if (!file.exists())
            return true;
        if (i + 1 == parts.size() || !inspect(path, true).valid() || !ordinary_path(path) ||
            FileManager::content_volume(path) != target.volume)
            return false;
    }
    return false;
}

revision inspect_file(const QString &path) {
    return ordinary_path(path) ? inspect(path, false) : revision{};
}

space_info inspect_space(const QString &path, bool directory) {
    if (!QDir::isAbsolutePath(path) || path.contains(QChar::Null) || QDir::fromNativeSeparators(path).startsWith("//"))
        return {};
    space_info result;
    result.revision = inspect(path, directory, &result);
    if (!result.revision.valid() || !ordinary_path(path))
        return {};
#ifndef Q_OS_WIN
    result.created = QFileInfo(path).birthTime().toMSecsSinceEpoch();
#endif
    return result;
}

space_info inspect_listed_directory(const QString &path) {
#ifdef Q_OS_WIN
    if (!ordinary_path(path))
        return {};
    space_info result;
    result.revision = inspect(path, true, &result, nullptr, true);
    if (!result.revision.valid() || !ordinary_path(path))
        return {};
    return result;
#else
    const QFileInfo directory(path);
    if (!directory.isReadable() || !directory.isExecutable())
        return {};
    return inspect_space(path, true);
#endif
}

bool open_current(QFile &input, const revision &expected) {
    if (!expected.valid() || inspect_file(input.fileName()) != expected)
        return false;
#ifdef Q_OS_WIN
    const auto path = QDir::toNativeSeparators(input.fileName()).toStdWString();
    const auto raw = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                 FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (raw == INVALID_HANDLE_VALUE)
        return false;
    const auto fd = _open_osfhandle(reinterpret_cast<intptr_t>(raw), _O_BINARY | _O_RDONLY);
    if (fd < 0) {
        CloseHandle(raw);
        return false;
    }
#else
    // O_NONBLOCK prevents a swapped-in FIFO from hanging the archive worker.
    const auto fd =
        ::open(QFile::encodeName(input.fileName()).constData(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0)
        return false;
#endif
    if (!input.open(fd, QIODevice::ReadOnly, QFileDevice::AutoCloseHandle)) {
#ifdef Q_OS_WIN
        _close(fd);
#else
        ::close(fd);
#endif
        return false;
    }
    return opened(input) == expected;
}

bool unchanged(QFile &input, const QString &path, const revision &expected) {
    return opened(input) == expected && inspect_file(path) == expected;
}

QByteArray digest(const QString &path, const revision &expected, const control &job) {
    return stream(path, expected, job, nullptr);
}

bool identical(const QString &left, const revision &first, const QString &right, const revision &second,
               const control &job) {
    if (!first.valid() || !second.valid() || first.size != second.size || first.identity == second.identity)
        return false;
    QFile a(left);
    QFile b(right);
    if (!open_current(a, first) || !open_current(b, second))
        return false;
    QByteArray block_a(block_size, Qt::Uninitialized);
    QByteArray block_b(block_size, Qt::Uninitialized);
    qint64 checked = 0;
    while (checked < first.size) {
        if (job.stopped())
            return false;
        const auto count = qMin<qint64>(block_a.size(), first.size - checked);
        if (a.read(block_a.data(), count) != count || b.read(block_b.data(), count) != count ||
            QByteArrayView(block_a.constData(), count) != QByteArrayView(block_b.constData(), count))
            return false;
        checked += count;
        if (job.progress)
            job.progress(right, checked);
    }
    return !job.stopped() && unchanged(a, left, first) && unchanged(b, right, second);
}

bool create_directory(const folder &root, const QString &relative) {
    StagedFile output;
    if (!output.prepare_directory(root, relative))
        return false;
    const auto location = inspect_folder(QDir(root.path).filePath(relative));
    return location.valid() && location.volume == root.volume && available(root);
}

bool store_bytes(const folder &root, const QString &relative, const QByteArray &bytes, const control &job) {
    StagedFile output;
    if (job.stopped() || !output.create(root, relative) || !output.write(bytes.constData(), bytes.size()) ||
        !available(root) || job.stopped() || !output.publish())
        return false;
    const auto path = QDir(root.path).filePath(relative);
    const auto stamp = inspect_file(path);
    return stamp.size == bytes.size() &&
           digest(path, stamp, job) == QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
}

static bool copy_one(const folder &source, const folder &target, entry &item, const QString &relative,
                     const control &job) {
    // A single attachment may be a temporary PNG. Backups and recursive transfers
    // always pass separate(), which requires two fully identified, persistent folders.
    const auto source_available = [&] {
        return source.valid() ? available(source)
                              : !source.identity.isEmpty() && QStorageInfo(source.path).fileSystemType() == "tmpfs" &&
                                    inspect_folder(source.path) == source;
    };
    if (!source_available() || !available(target) || !inside(source.path, item.path) ||
        !safe_relative(QDir(source.path).relativeFilePath(item.path)) ||
        item.destination != QDir(target.path).filePath(relative) || !free_path(target, relative) ||
        FileManager::content_volume(item.path) != source.volume || inspect_file(item.path) != item.original) {
        item.reason =
            QCoreApplication::translate("Fora.Deck", "The source, drive or destination changed. Check again.");
        return false;
    }
    const auto space_error = [] {
        return QCoreApplication::translate("Fora.Deck", "Not enough free space. The original is unchanged.");
    };
    const auto free = QStorageInfo(target.path).bytesAvailable();
    if (free >= 0 && item.original.size > free) {
        item.reason = space_error();
        return false;
    }
    StagedFile output;
    if (!output.create(target, relative)) {
        item.reason = output.no_space ? space_error()
                                      : QCoreApplication::translate("Fora.Deck",
                                                                    "Cannot create a new file in the selected folder.");
        return false;
    }
    const auto actual = stream(item.path, item.original, job, &output);
    if (actual.isEmpty() || (!item.digest.isEmpty() && item.digest != actual) || !source_available() ||
        !available(target) || !free_path(target, relative) || job.stopped() || !output.publish()) {
        item.reason =
            output.no_space
                ? space_error()
                : QCoreApplication::translate("Fora.Deck", "Copy interrupted or file changed. Check the folder again.");
        return false;
    }
    item.digest = actual;
    item.peer = item.destination;
    item.other = inspect_file(item.peer);
    if (!identical(item.path, item.original, item.peer, item.other, job) || !source_available() || !available(target)) {
        item.reason = QCoreApplication::translate("Fora.Deck", "A file was written but could not be verified.");
        return false;
    }
    return true;
}

bool copy_file(const folder &source, const folder &target, entry &item, const QString &relative, const control &job) {
    if (!separate(source, target)) {
        item.reason =
            QCoreApplication::translate("Fora.Deck", "The source, drive or destination changed. Check again.");
        return false;
    }
    return copy_one(source, target, item, relative, job);
}

bool copy_attachment(const folder &target, entry &item, const QString &relative, const control &job) {
    const auto source = inspect_folder(QFileInfo(item.path).absolutePath());
    return !relative.contains('/') && source.identity != target.identity &&
           copy_one(source, target, item, relative, job);
}

inventory scan(const folder &root, const control &job) {
    inventory result;
    QStringList pending{root.path};
    QSet<QByteArray> visited;
    qsizetype paths = 0;
    qsizetype path_bytes = 0;
    const auto issue = [&](const QString &path) {
        result.partial = true;
        if (result.issues.size() < 32)
            result.issues.append(path);
    };
    while (!pending.isEmpty() && !job.stopped()) {
        const auto directory = pending.takeLast();
        if (job.progress)
            job.progress(directory, 0);
        const auto metadata = inspect_folder(directory);
        if (!metadata.valid() || metadata.volume != root.volume || visited.contains(metadata.identity) ||
            (directory == root.path ? !same_location(root, metadata) : !available(root))) {
            issue(directory);
            continue;
        }
        visited.insert(metadata.identity);
        if (directory != root.path)
            result.directories.append(QDir(root.path).relativeFilePath(directory));
        std::error_code error;
        std::filesystem::directory_iterator next(filesystem_path(directory), error);
        const std::filesystem::directory_iterator end;
        while (!error && next != end && !job.stopped()) {
            const auto native = next->path();
            const auto path = QDir::fromNativeSeparators(path_text(native));
            const auto relative = QDir(root.path).relativeFilePath(path);
            next.increment(error);
            path_bytes += path.size() * sizeof(QChar);
            if (++paths > max_entries || path_bytes > 128 * 1024 * 1024) {
                issue(directory);
                return result;
            }
            const auto info = QFileInfo(path);
            entry item;
            item.relative = relative;
            item.path = path;
            if (filesystem_path(path) == native && safe_relative(relative) &&
                !info.fileName().startsWith(".foradeck-part-") && !info.isSymbolicLink() && !info.isJunction()) {
                if (info.isDir()) {
                    pending.append(path);
                    continue;
                }
                if (info.isReadable()) {
                    item.original = inspect_file(path);
#ifndef Q_OS_WIN
                    // A single Linux file can be a mount point even if its parent is on the approved device.
                    if (item.original.valid() &&
                        item.original.identity.first(sizeof(dev_t)) != root.identity.first(sizeof(dev_t)))
                        item.original = {};
#endif
                }
            }
            if (!item.original.valid()) {
                issue(path);
                item.reason = QCoreApplication::translate(
                    "Fora.Deck", "Unreadable file, link, unfinished copy or unsupported path.");
            }
            result.files.append(std::move(item));
        }
        if (error || !available(metadata))
            issue(directory);
    }
    std::sort(result.files.begin(), result.files.end(),
              [](const auto &a, const auto &b) { return a.relative < b.relative; });
    result.directories.sort();
    return result;
}
}
}
