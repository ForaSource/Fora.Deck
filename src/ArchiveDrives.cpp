#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSettings>
#include <QStorageInfo>
#include <QUuid>

#include "ArchiveStorage.h"
#include "FileManager.h"
#include "PathHelpers.h"
#ifdef Q_OS_WIN
#include <windows.h>

#include <array>
#include <QScopeGuard>
#include <winioctl.h>
#else
#include <sys/stat.h>
#include <sys/sysmacros.h>
#endif

namespace archive {
namespace {
using storage::device;

QString relative_location(const folder &reference) {
    const QStorageInfo mounted(reference.path);
    if (!mounted.isReady())
        return {};
    const auto relative = QDir(mounted.rootPath()).relativeFilePath(reference.path);
    return relative == "." || storage::safe_relative(relative) ? relative : QString{};
}

QString reminder_location(const QSettings &settings, const folder &reference) {
    const auto previous = reconnect_reminder(settings);
    if (previous.enabled() && previous.reference == reference)
        return previous.relative;
    if (!supports_reminders(reference) || !available(reference))
        return {};
    return relative_location(reference);
}

void set_reminder(QSettings &settings, const QString &relative) {
    if (relative.isEmpty())
        settings.remove("archive/reconnectRelative");
    else
        settings.setValue("archive/reconnectRelative", relative);
}

bool virtual_model(const QByteArray &description) {
    const auto text = description.toLower();
    for (const auto *name :
         {"virtual", "vmware", "vbox", "qemu", "xen", "virtio", "hyper-v", "elastic block store", "persistentdisk"})
        if (text.contains(name))
            return true;
    return false;
}

#ifdef Q_OS_WIN
device physical_device(const QString &path) {
    auto root = QDir::toNativeSeparators(QStorageInfo(path).rootPath());
    if (!root.endsWith('\\'))
        root.append('\\');
    wchar_t guid[MAX_PATH]{};
    if (!GetVolumeNameForVolumeMountPointW(root.toStdWString().c_str(), guid, MAX_PATH))
        return {};
    const auto volume_name = QString::fromWCharArray(guid).chopped(1).toStdWString();
    const auto volume =
        CreateFileW(volume_name.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (volume == INVALID_HANDLE_VALUE)
        return {};
    const auto release_volume = qScopeGuard([&] { CloseHandle(volume); });
    VOLUME_DISK_EXTENTS extents{};
    DWORD size = 0;
    if (!DeviceIoControl(volume, IOCTL_VOLUME_GET_VOLUME_DISK_EXTENTS, nullptr, 0, &extents, sizeof(extents), &size,
                         nullptr) ||
        size < sizeof(extents) || extents.NumberOfDiskExtents != 1)
        return {};
    const auto name = QStringLiteral(R"(\\.\PhysicalDrive%1)").arg(extents.Extents[0].DiskNumber);
    const auto disk = CreateFileW(name.toStdWString().c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                  OPEN_EXISTING, 0, nullptr);
    if (disk == INVALID_HANDLE_VALUE)
        return {};
    const auto release_disk = qScopeGuard([&] { CloseHandle(disk); });
    STORAGE_PROPERTY_QUERY query{};
    query.PropertyId = StorageDeviceProperty;
    query.QueryType = PropertyStandardQuery;
    alignas(STORAGE_DEVICE_DESCRIPTOR) std::array<char, 4096> buffer{};
    if (!DeviceIoControl(disk, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query), buffer.data(), DWORD(buffer.size()),
                         &size, nullptr) ||
        size < sizeof(STORAGE_DEVICE_DESCRIPTOR))
        return {};
    const auto *descriptor = reinterpret_cast<const STORAGE_DEVICE_DESCRIPTOR *>(buffer.data());
    switch (descriptor->BusType) {
    case BusTypeAta:
    case BusTypeSata:
    case BusTypeNvme:
    case BusTypeUsb:
    case BusTypeSd:
    case BusTypeMmc:
        break;
    default:
        return {};
    }
    const auto field = [&](DWORD offset) {
        if (!offset || offset >= size || size > buffer.size())
            return QByteArray{};
        const auto text = QByteArrayView(buffer.data() + offset, size - offset);
        const auto length = text.indexOf('\0');
        return length < 0 ? QByteArray{} : text.first(length).toByteArray().trimmed();
    };
    if (virtual_model(field(descriptor->VendorIdOffset) + ' ' + field(descriptor->ProductIdOffset)))
        return {};
    return {name, field(descriptor->SerialNumberOffset)};
}
#else
device physical_device(const QString &path) {
    // Multi-device filesystems, RAID and device mapper need more than a single parent lookup.
    static const QSet<QByteArray> ordinary{"ext2", "ext3", "ext4", "xfs", "f2fs", "vfat", "exfat", "ntfs", "ntfs3"};
    if (!ordinary.contains(QStorageInfo(path).fileSystemType().toLower()))
        return {};
    struct stat info {};
    if (::stat(QFile::encodeName(path).constData(), &info) != 0)
        return {};
    const auto node = QStringLiteral("/sys/dev/block/%1:%2").arg(major(info.st_dev)).arg(minor(info.st_dev));
    auto disk = QFileInfo(node).canonicalFilePath();
    if (disk.isEmpty() || disk.contains("/virtual/") || disk.contains("/virtio") || disk.contains("/xen"))
        return {};
    if (QFileInfo::exists(disk + "/partition"))
        disk = QFileInfo(disk).absolutePath();
    return storage::linux_disk(disk);
}
#endif
}

#ifdef Q_OS_LINUX
storage::device storage::linux_disk(const QString &disk) {
    const auto hardware = QFileInfo(disk + "/device").canonicalFilePath();
    const QDir slaves(disk + "/slaves");
    if (hardware.isEmpty() || !slaves.isReadable() ||
        !slaves.entryList(QDir::AllEntries | QDir::NoDotAndDotDot).isEmpty())
        return {};
    const auto read = [](const QString &name) {
        QFile input(name);
        return input.open(QIODevice::ReadOnly) ? input.read(512).trimmed() : QByteArray{};
    };
    const auto vendor = read(hardware + "/vendor");
    if (virtual_model(vendor + ' ' + read(hardware + "/model")))
        return {};
    // Namespace IDs can differ on one NVMe controller. Remote controllers
    // (TCP, RDMA and Fibre Channel) cannot establish a local physical disk.
    if (QFileInfo(disk).fileName().startsWith("nvme")) {
        if (read(hardware + "/transport") != "pcie")
            return {};
        return {hardware, read(hardware + "/serial")};
    }
    // A WWID can describe a logical unit of a RAID array or an enclosure.
    // Use the nearest USB device's identity, never an upstream hub or a LUN.
    if (hardware.contains("/usb")) {
        static const QRegularExpression usb_node(R"(^[0-9]+-[0-9]+(?:\.[0-9]+)*$)");
        auto parent = QDir(hardware);
        while (!parent.isRoot()) {
            if (usb_node.match(parent.dirName()).hasMatch()) {
                if (QFileInfo::exists(parent.filePath("idVendor")) && QFileInfo::exists(parent.filePath("idProduct")))
                    return {hardware, read(parent.filePath("serial"))};
                break;
            }
            if (!parent.cdUp())
                break;
        }
        return {};
    }
    static const QRegularExpression direct_ata(R"(/ata[0-9]+/host[0-9]+/)");
    if (vendor == "ATA" && direct_ata.match(hardware).hasMatch()) {
        for (const auto &name : {hardware + "/wwid", disk + "/wwid", hardware + "/serial"}) {
            const auto id = read(name);
            if (!id.isEmpty())
                return {hardware, id};
        }
        return {hardware, {}};
    }
    return {};
}
#endif

placement drive_placement(const QString &first, const QString &second) {
    if (first.isEmpty() || second.isEmpty() || !QFileInfo(first).isAbsolute() || !QFileInfo(second).isAbsolute() ||
        !QFileInfo::exists(first) || !QFileInfo::exists(second))
        return placement::unknown;
    const auto a = FileManager::content_volume(first);
    const auto b = FileManager::content_volume(second);
    if (a.isEmpty() || b.isEmpty())
        return placement::unknown;
    if (a == b && QStorageInfo(first).device() == QStorageInfo(second).device())
        return placement::same_volume;
    const auto left = physical_device(first);
    const auto right = physical_device(second);
    if (left.local_id.isEmpty() || right.local_id.isEmpty() || FileManager::content_volume(first) != a ||
        FileManager::content_volume(second) != b)
        return placement::unknown;
    if (left.local_id == right.local_id)
        return placement::same_drive;
    if (left.serial.isEmpty() || right.serial.isEmpty() || left.serial == right.serial)
        return placement::unknown;
    return placement::different_drives;
}

bool supports_reminders(const folder &reference) {
    if (!reference.valid())
        return false;
#ifdef Q_OS_WIN
    // The volume device must be a GUID path, never a drive letter.
    const auto device = QString::fromLatin1(QByteArray::fromHex(reference.volume.toLatin1()));
    return device.startsWith(QStringLiteral(R"(\\?\Volume{)"), Qt::CaseInsensitive) &&
           !QUuid(device.mid(10, 38)).isNull();
#else
    static const QRegularExpression filesystem_uuid(R"(^uuid:[0-9a-fA-F-]{8,64}:[0-9a-f]*$)");
    return filesystem_uuid.match(reference.volume).hasMatch();
#endif
}

bool same_reference(const folder &previous, const folder &candidate) {
    if (!supports_reminders(previous) || !candidate.valid() || previous.volume != candidate.volume ||
        !storage::same_creation(previous, candidate))
        return false;
#ifdef Q_OS_WIN
    return previous.identity == candidate.identity;
#else
    // Device numbers can change across mounts. Compare the inode only after confirming the UUID and subvolume.
    constexpr auto bytes = sizeof(dev_t) + sizeof(ino_t);
    return previous.identity.size() == bytes && candidate.identity.size() == bytes &&
           previous.identity.sliced(sizeof(dev_t)) == candidate.identity.sliced(sizeof(dev_t));
#endif
}

reminder reconnect_reminder(const QSettings &settings) {
    auto location = reference_location(settings);
    auto relative = settings.value("archive/reconnectRelative").toString();
    if (!supports_reminders(location) || (relative != "." && !storage::safe_relative(relative)))
        return {};
    return {std::move(location), std::move(relative)};
}

bool request_reminder(QSettings &settings, bool enabled) {
    if (settings.property("profile_locked").toBool())
        return false;
    const auto relative = enabled ? reminder_location(settings, reference_location(settings)) : QString{};
    if (enabled && relative.isEmpty())
        return false;
    set_reminder(settings, relative);
    return true;
}

storage::save_result storage::save_protection(QSettings &settings, const QStringList &important,
                                              const folder &reference, const QStringList &exclusions, bool remind) {
    if (settings.property("profile_locked").toBool())
        return save_result::failed;
    // Validate before touching the old exclusions or comparison history.
    // QSettings can flush changes even if the user later cancels this dialog.
    const auto relative = remind ? reminder_location(settings, reference) : QString{};
    if (remind && relative.isEmpty())
        return save_result::unavailable;
    if (settings.status() != QSettings::NoError)
        return save_result::failed;
    QVariantMap previous;
    settings.beginGroup("archive");
    const auto keys = settings.allKeys();
    for (const auto &key : keys)
        previous.insert(key, settings.value(key));
    settings.endGroup();
    save_folders(settings, important, reference, exclusions);
    set_reminder(settings, relative);
    settings.sync();
    if (settings.status() == QSettings::NoError)
        return save_result::saved;
    // Keep active in-process protections intact if the settings file cannot be written.
    settings.remove("archive");
    for (auto it = previous.cbegin(); it != previous.cend(); ++it)
        settings.setValue("archive/" + it.key(), it.value());
    return save_result::failed;
}

folder find_reference(const reminder &request) {
    if (!supports_reminders(request.reference) ||
        (request.relative != "." && !storage::safe_relative(request.relative)))
        return {};
    folder found;
    // A directly accessible filesystem can be omitted from Qt's mount inventory.
    // Validate the saved path as a candidate, then still reject ambiguous matches.
    const auto selected = inspect_folder(request.reference.path);
    if (same_reference(request.reference, selected) && relative_location(selected) == request.relative)
        found = selected;
    const auto volumes = QStorageInfo::mountedVolumes();
    for (const auto &volume : volumes) {
        const auto root = volume.rootPath();
        if (!volume.isReady() || root.isEmpty() || FileManager::content_volume(root) != request.reference.volume)
            continue;
        const auto location = inspect_folder(QDir::cleanPath(QDir(root).filePath(request.relative)));
        if (!same_reference(request.reference, location) || relative_location(location) != request.relative)
            continue;
        if (found.valid() && found != location) {
#ifdef Q_OS_LINUX
            // A bind mount can expose the same live directory twice. Prefer the verified original path only
            // when both the device and inode match, not just the filesystem UUID and relative name.
            if (found.path == request.reference.path && found.identity == location.identity &&
                found.created_ns == location.created_ns)
                continue;
#endif
            return {};
        }
        found = location;
    }
    return found;
}

bool accept_reference(QSettings &settings, const folder &candidate) {
    const auto request = reconnect_reminder(settings);
    if (settings.property("profile_locked").toBool() || !request.enabled() ||
        !same_reference(request.reference, candidate) || !available(candidate) ||
        relative_location(candidate) != request.relative)
        return false;
    // Preserve historical observations only for the same selected folder.
    settings.setValue("archive/folder", candidate.path);
    settings.setValue("archive/identity", candidate.identity);
    settings.setValue("archive/createdNs", candidate.created_ns);
    settings.remove("archive/checkedBefore");
    return true;
}
}
