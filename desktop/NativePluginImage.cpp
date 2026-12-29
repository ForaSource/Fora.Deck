#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonObject>
#include <QLibraryInfo>
#include <QPluginLoader>
#include <QScopeGuard>
#include <QSettings>
#include <QUuid>

#include "../sdk/foradeck/plugin_v1.h"
#include "NativePluginImage.h"
#include "PluginPackage.h"
#include "ProfileSettings.h"

#ifdef Q_OS_WIN
#include <aclapi.h>
#include <array>
#include <qt_windows.h>
#include <sddl.h>
#include <vector>
#else
#include <sys/stat.h>
#include <unistd.h>

#include <QTemporaryDir>
#endif

namespace {
QString message(const char *text) {
    return QCoreApplication::translate("Fora.Deck", text);
}

#ifdef Q_OS_WIN
struct CloseHandleDeleter {
    void operator()(HANDLE handle) const { CloseHandle(handle); }
};

using FileHandle = std::unique_ptr<void, CloseHandleDeleter>;

const wchar_t *wide(const QString &value) {
    return reinterpret_cast<const wchar_t *>(value.utf16());
}

FileHandle open_path(const QString &path, DWORD access, DWORD sharing, bool directory) {
    const auto handle =
        CreateFileW(wide(path), access, sharing, nullptr, OPEN_EXISTING,
                    FILE_FLAG_OPEN_REPARSE_POINT | (directory ? FILE_FLAG_BACKUP_SEMANTICS : 0), nullptr);
    if (handle == INVALID_HANDLE_VALUE)
        return {};
    FileHandle result(handle);
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle, &info) || (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ||
        bool(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != directory || (!directory && info.nNumberOfLinks != 1))
        return {};
    return result;
}

bool private_acl(HANDLE handle, PSID user) {
    PSID owner = nullptr;
    PACL acl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (GetSecurityInfo(handle, SE_FILE_OBJECT, OWNER_SECURITY_INFORMATION | DACL_SECURITY_INFORMATION, &owner, nullptr,
                        &acl, nullptr, &descriptor) != ERROR_SUCCESS)
        return false;
    const auto free_descriptor = qScopeGuard([&] { LocalFree(descriptor); });
    SECURITY_DESCRIPTOR_CONTROL control{};
    DWORD revision = 0;
    void *first_ace = nullptr;
    if (!owner || !EqualSid(owner, user) || !acl || acl->AceCount != 1 ||
        !GetSecurityDescriptorControl(descriptor, &control, &revision) || !(control & SE_DACL_PROTECTED) ||
        !GetAce(acl, 0, &first_ace))
        return false;
    auto *ace = static_cast<ACCESS_ALLOWED_ACE *>(first_ace);
    return ace->Header.AceType == ACCESS_ALLOWED_ACE_TYPE && ace->Header.AceFlags == 0 &&
           ace->Mask == FILE_ALL_ACCESS && EqualSid(&ace->SidStart, user);
}

QByteArray object_identity(HANDLE handle) {
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(handle, &info) || (!info.nFileIndexLow && !info.nFileIndexHigh))
        return {};
    return QByteArray::number(info.dwVolumeSerialNumber) + '/' + QByteArray::number(info.nFileIndexHigh) + '/' +
           QByteArray::number(info.nFileIndexLow) + '/' + QByteArray::number(info.ftCreationTime.dwHighDateTime) + '/' +
           QByteArray::number(info.ftCreationTime.dwLowDateTime);
}

bool remove_staged(const QString &path, const QByteArray &folder_id, const QByteArray &file_id, PSID user) {
    const auto missing = [] {
        const auto error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND;
    };
    const auto remove = [](HANDLE handle) {
        FILE_DISPOSITION_INFO disposition{TRUE};
        return SetFileInformationByHandle(handle, FileDispositionInfo, &disposition, sizeof(disposition)) != FALSE;
    };
    // The TEMP parents are pinned by the caller. Never remove by name after the identity check.
    constexpr auto access = READ_CONTROL | FILE_READ_ATTRIBUTES | DELETE;
    const auto folder = open_path(path, access, FILE_SHARE_READ, true);
    if (!folder)
        return missing();
    if (folder_id.isEmpty() || object_identity(folder.get()) != folder_id || !private_acl(folder.get(), user))
        return false;
    if (!file_id.isEmpty()) {
        const auto name = path.section(u'\\', -1);
        const auto file = open_path(path + u'\\' + name + ".dll", access, FILE_SHARE_READ, false);
        if (!file) {
            if (!missing())
                return false;
        } else if (object_identity(file.get()) != file_id || !private_acl(file.get(), user) || !remove(file.get())) {
            return false;
        }
    }
    return remove(folder.get());
}
#else
bool trusted_temp_path(const QString &path) {
    const auto user = geteuid();
    const auto trusted_directory = [user](const QString &directory) {
        struct stat info {};
        const auto name = QFile::encodeName(directory);
        // A sticky directory owned by root or this user protects its trusted entries from other users.
        return lstat(name.constData(), &info) == 0 && S_ISDIR(info.st_mode) &&
               (info.st_uid == 0 || info.st_uid == user) &&
               (!(info.st_mode & (S_IWGRP | S_IWOTH)) || (info.st_mode & S_ISVTX));
    };
    QString current = "/";
    if (!trusted_directory(current))
        return false;
    for (const auto &part : path.split(u'/', Qt::SkipEmptyParts)) {
        if (!current.endsWith(u'/'))
            current += u'/';
        current += part;
        if (!trusted_directory(current))
            return false;
    }
    return true;
}
#endif
}

QVariantMap native_plugin_image::retry_cleanup(const QVariantMap &pending, const QString &session,
                                               const cleanup &remove) {
    QVariantMap remaining;
    for (auto it = pending.cbegin(); it != pending.cend(); ++it) {
        const QUuid id(it.key());
        const auto record = it.value().toMap();
        const auto owner = record.value("session").toString();
        const auto folder = record.value("folder").toByteArray();
        if (id.isNull() || id.toString(QUuid::WithoutBraces) != it.key() || owner.isEmpty() || folder.isEmpty())
            continue;
        if (owner == session || !remove(it.key(), folder, record.value("file").toByteArray()))
            remaining.insert(it.key(), record);
    }
    return remaining;
}

QString native_plugin_image::cleanup_key(const QSettings &store) {
    return "nativeImages/" + profile_settings::profile_identity(store);
}

namespace {
const QString &cleanup_session() {
    static const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    return id;
}

void save_pending(QSettings &store, const QVariantMap &pending) {
    const auto key = native_plugin_image::cleanup_key(store);
    if (pending.isEmpty())
        store.remove(key);
    else
        store.setValue(key, pending);
    if (!profile_settings::sync(store))
        qWarning("Cannot save the native plugin cleanup queue.");
}

#ifdef Q_OS_WIN
struct private_temp {
    QString path;
    std::vector<FileHandle> parents;
    alignas(TOKEN_USER) std::array<BYTE, sizeof(TOKEN_USER) + SECURITY_MAX_SID_SIZE> token_data{};
    PSID user() const { return reinterpret_cast<const TOKEN_USER *>(token_data.data())->User.Sid; }
    QString staging_path(const QString &id) const {
        return QDir::toNativeSeparators(QDir(path).filePath("foradeck-native-" + id));
    }
};

bool pin_temp(private_temp &temp, QString &error) {
    error = message("Native plugins require a local fixed drive with access control for the TEMP folder.");
    temp.path = QDir::cleanPath(QDir::tempPath());
    const auto &temp_path = temp.path;
    if (temp_path.size() < 3 || temp_path.mid(1, 2) != ":/")
        return {};
    const auto root = QDir::toNativeSeparators(temp_path.first(3));
    DWORD volume_flags = 0;
    if (GetDriveTypeW(wide(root)) != DRIVE_FIXED ||
        !GetVolumeInformationW(wide(root), nullptr, 0, nullptr, nullptr, &volume_flags, nullptr, 0) ||
        !(volume_flags & FILE_PERSISTENT_ACLS))
        return {};

    error = message("The temporary folder is unavailable or its permissions are unsuitable for native plugins.");
    // Pin each directory against writes and renames. Reject junctions and mount points.
    auto parent_path = root;
    const auto pin_parent = [&] {
        auto handle = open_path(parent_path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ, true);
        if (!handle)
            return false;
        temp.parents.push_back(std::move(handle));
        return true;
    };
    if (!pin_parent())
        return {};
    for (const auto &part : temp_path.sliced(3).split(u'/', Qt::SkipEmptyParts)) {
        if (!parent_path.endsWith(u'\\'))
            parent_path += u'\\';
        parent_path += part;
        if (!pin_parent())
            return {};
    }

    error = message("Could not create a private temporary folder for the native plugin.");
    HANDLE token_handle = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token_handle))
        return {};
    const FileHandle token(token_handle);
    DWORD token_size = 0;
    return GetTokenInformation(token.get(), TokenUser, temp.token_data.data(), temp.token_data.size(), &token_size);
}
#endif
}

void native_plugin_image::retry_pending(QSettings &store, const cleanup &remove) {
    const auto pending = store.value(cleanup_key(store)).toMap();
    if (pending.isEmpty())
        return;
    auto action = remove;
#ifdef Q_OS_WIN
    private_temp temp;
    if (!action) {
        QString error;
        if (!pin_temp(temp, error))
            return;
        const auto profile = QFileInfo(store.fileName()).dir().canonicalPath();
        if (profile.isEmpty())
            return;
        action = [&temp, profile](const auto &id, const auto &folder, const auto &file) {
            const auto path = temp.staging_path(id);
            const auto candidate = QDir::fromNativeSeparators(path) + '/';
            const auto root = profile + '/';
            if (candidate.startsWith(root, Qt::CaseInsensitive) || root.startsWith(candidate, Qt::CaseInsensitive))
                return false;
            return remove_staged(path, folder, file, temp.user());
        };
    }
#endif
    if (!action)
        return;
    const auto remaining = retry_cleanup(pending, cleanup_session(), action);
    if (remaining != pending)
        save_pending(store, remaining);
}

std::unique_ptr<QPluginLoader> load_native_plugin(const QByteArray &entry, QString &error, QSettings *store) {
#ifdef Q_OS_WIN
    private_temp temp;
    if (!pin_temp(temp, error))
        return {};
    const auto user = temp.user();
    wchar_t *sid = nullptr;
    if (!ConvertSidToStringSidW(user, &sid))
        return {};
    const auto free_sid = qScopeGuard([&] { LocalFree(sid); });
    const auto sid_text = QString::fromWCharArray(sid);
    const auto sddl = "O:" + sid_text + "D:P(A;;FA;;;" + sid_text + ')';
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(wide(sddl), SDDL_REVISION_1, &descriptor, nullptr))
        return {};
    const auto free_descriptor = qScopeGuard([&] { LocalFree(descriptor); });
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), descriptor, FALSE};

    const auto staging_id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const auto staging_name = "foradeck-native-" + staging_id;
    const auto directory_path = temp.staging_path(staging_id);
    if (!CreateDirectoryW(wide(directory_path), &security))
        return {};
    QByteArray folder_id, file_id;
    const auto cleanup = qScopeGuard([&] {
        if (!remove_staged(directory_path, folder_id, file_id, user)) {
            if (store && !folder_id.isEmpty()) {
                // Qt may retain the DLL until process exit. Retry at the next startup of this profile.
                auto pending = store->value(native_plugin_image::cleanup_key(*store)).toMap();
                pending.insert(staging_id,
                               QVariantMap{{"session", cleanup_session()}, {"folder", folder_id}, {"file", file_id}});
                save_pending(*store, pending);
            } else
                qWarning("Cannot remove the private native plugin image.");
        }
    });
    const auto directory = open_path(directory_path, READ_CONTROL | FILE_READ_ATTRIBUTES, FILE_SHARE_READ, true);
    if (!directory || !private_acl(directory.get(), user))
        return {};
    folder_id = object_identity(directory.get());
    if (folder_id.isEmpty())
        return {};

    error = message("Could not write or verify the native plugin file. Check free space and folder permissions.");
    // A unique DLL name also keeps the Win32 loader from mistaking it for another module.
    const auto filename = QDir(QDir::fromNativeSeparators(directory_path)).filePath(staging_name + ".dll");
    const auto native_filename = QDir::toNativeSeparators(filename);
    const auto writer = CreateFileW(wide(native_filename), GENERIC_WRITE | FILE_READ_ATTRIBUTES, 0, &security,
                                    CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (writer == INVALID_HANDLE_VALUE)
        return {};
    file_id = object_identity(writer);
    const auto size = static_cast<DWORD>(entry.size());
    DWORD written = 0;
    const auto stored = WriteFile(writer, entry.constData(), size, &written, nullptr);
    CloseHandle(writer);
    if (!stored || written != size || file_id.isEmpty())
        return {};
    // Hold this handle while Qt reads metadata and the OS maps the image.
    const auto image = open_path(native_filename, GENERIC_READ, FILE_SHARE_READ, false);
    if (!image || !private_acl(image.get(), user) || object_identity(image.get()) != file_id)
        return {};
#else
    Q_UNUSED(store);
    error = message("The temporary folder is unavailable or its permissions are unsuitable for native plugins.");
    const auto temp_path = QFileInfo(QDir::tempPath()).canonicalFilePath();
    if (temp_path.isEmpty() || !trusted_temp_path(temp_path))
        return {};

    error = message("Could not create a private temporary folder for the native plugin.");
    const QTemporaryDir directory(QDir(temp_path).filePath("foradeck-native-XXXXXX"));
    if (!directory.isValid())
        return {};
    const auto directory_name = QFile::encodeName(directory.path());
    struct stat dir_info {};
    if (lstat(directory_name.constData(), &dir_info) != 0 || !S_ISDIR(dir_info.st_mode) ||
        dir_info.st_uid != geteuid() || (dir_info.st_mode & 0777) != 0700)
        return {};

    error = message("Could not write or verify the native plugin file. Check free space and folder permissions.");
    const auto filename = directory.filePath(foradeck::plugin_entry_name(foradeck::plugin_kind::native));
    QFile image(filename);
    if (!image.open(QIODevice::WriteOnly | QIODevice::NewOnly) || image.write(entry) != entry.size() ||
        !image.flush() || fchmod(image.handle(), 0400) != 0)
        return {};
    struct stat file_info {};
    if (fstat(image.handle(), &file_info) != 0 || !S_ISREG(file_info.st_mode) || file_info.st_uid != geteuid() ||
        (file_info.st_mode & 0777) != 0400 || file_info.st_nlink != 1 || file_info.st_size != entry.size())
        return {};
    image.close();
#endif

    auto loader = std::make_unique<QPluginLoader>(filename);
    loader->setLoadHints(QLibrary::PreventUnloadHint);
    const auto metadata = loader->metaData();
    if (metadata.value("IID").toString() != QLatin1String(FORADECK_PLUGIN_V1_IID)) {
        error = message("This native plugin has an incompatible interface.");
        return {};
    }
#ifdef Q_OS_WIN
    // Check Qt's version and build mode before mapping the image ourselves.
    const auto qt_version = metadata.value("version").toInt();
#ifdef Q_CC_MINGW
    constexpr bool qt_debug_must_match = QT_CONFIG(debug_and_release);
#else
    constexpr bool qt_debug_must_match = true;
#endif
    if ((qt_version >> 16) != QT_VERSION_MAJOR || ((qt_version >> 8) & 0xff) > QT_VERSION_MINOR ||
        (qt_debug_must_match && metadata.value("debug").toBool() != QLibraryInfo::isDebugBuild())) {
        error = message("This native plugin has an incompatible interface.");
        return {};
    }
    // Qt uses LoadLibrary; resolve imports under the restricted search policy first.
    const auto module = LoadLibraryExW(wide(native_filename), nullptr,
                                       LOAD_LIBRARY_SEARCH_APPLICATION_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!module) {
        const auto code = GetLastError();
        error = message("Could not load the verified native plugin (Windows error %1).").arg(code);
        return {};
    }
    const auto release_module = qScopeGuard([&] { FreeLibrary(module); });
#endif
    if (!loader->load()) {
        // Qt's loader error may include the user's full staging path.
        error = message("Could not load the native plugin. Check its required libraries and system compatibility.");
        return {};
    }
    error.clear();
    return loader;
}
