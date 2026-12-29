#include <algorithm>
#include <iomanip>
#include <ostream>
#include <stdexcept>

#include "Application.h"

std::uint32_t Application::launch() {
    return this->launch({}, this->file_path.parent_path());
}

std::ostream &operator<<(std::ostream &stream, const Application &application) {
    const auto path_utf8 = application.get_file_path().u8string();
    const std::string path_string(path_utf8.begin(), path_utf8.end());

    return stream << "Application object: {\n"
                  << "\tPID: " << application.get_pid() << "\n"
                  << "\tTitle: " << application.get_file_title() << "\n"
                  << "\tPath: " << std::quoted(path_string) << " }";
}

void Application::set_executable(std::filesystem::path const &file_path) {
    if (file_path.empty()) {
        throw std::invalid_argument("Application executable path is empty");
    }
    std::filesystem::path executable_path = std::filesystem::absolute(file_path);

    const auto application_name = this->read_application_name(executable_path);

    if (this->file_path != executable_path) {
        this->process_handle.reset();
        this->pid = 0;
    }
    this->file_path = executable_path;
    this->file_title = application_name;
}

Application::Application() {
    this->set_empty();
}

Application::Application(const std::string &file_title, const std::filesystem::path &executable_path) : Application() {
    if (!executable_path.empty()) {
        this->set_executable(executable_path);
    }
    this->file_title = file_title;
}

Application::Application(const std::filesystem::path &executable_path) {
    this->set_executable(executable_path);
}

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QRegularExpression>
#include <QStorageInfo>
#include <QtEndian>
#ifdef Q_OS_WIN
#include <windows.h>

#include <QSettings>
#endif
#include "PathHelpers.h"

QString Application::target_kind(const app_record &record) {
    return record.target_kind.isEmpty()
               ? (QFileInfo(record.path).suffix() == "desktop" ? QString("desktop") : QString("executable"))
               : record.target_kind;
}

bool Application::file_target(const app_record &record) {
    const auto kind = target_kind(record);
    return kind == "executable" || kind == "desktop";
}

QString Application::process_path(const app_record &record) {
    if (file_target(record))
        return record.path;
    return target_kind(record) == "steam" && QFileInfo(record.executable_path).isAbsolute() ? record.executable_path
                                                                                            : QString{};
}

QString Application::application_path(const app_record &record) {
    if (target_kind(record) == "steam")
        return record.executable_path.isEmpty() ? record.installation_directory : record.executable_path;
    return record.path;
}

void Application::validate_launch_target(const app_record &record) {
    validate_stored_launch_target(record);
#ifdef Q_OS_WIN
    if (file_target(record) && (target_kind(record) != "executable" || !is_windows_launch_file(QFileInfo(record.path))))
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck", "Unsupported Windows executable target").toStdString());
#endif
}

void Application::validate_stored_launch_target(const app_record &record) {
    const auto kind = target_kind(record);
    if (record.path.isEmpty() || record.path.size() > catalog_limits::text_length ||
        record.path.contains(QChar::Null) || record.arguments.contains(QChar::Null) ||
        record.working_directory.contains(QChar::Null))
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck", "Launch target is empty, too long, or contains a null character")
                .toStdString());
    // Metadata can travel between Windows and Linux profiles without becoming a launch target.
    static const QRegularExpression absolute_metadata_path(R"(^(/|[A-Za-z]:[/\\]|\\\\[^\\/]+[/\\][^\\/]+))");
    if (record.executable_path.size() > catalog_limits::text_length || record.executable_path.contains(QChar::Null) ||
        (!record.executable_path.isEmpty() && !absolute_metadata_path.match(record.executable_path).hasMatch()))
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck", "Invalid executable metadata path").toStdString());
    if (file_target(record)) {
        if (!QFileInfo(record.path).isAbsolute())
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck", "Launch path must be absolute").toStdString());
        if ((kind == "desktop") != record.path.endsWith(".desktop"))
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck", "Desktop files require the desktop target type")
                    .toStdString());
        return;
    }
    if (!record.arguments.isEmpty() || !record.working_directory.isEmpty())
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck",
                                        "This target type does not accept arguments or a working directory")
                .toStdString());
    if (kind == "steam") {
        static const QRegularExpression app_id("^[1-9][0-9]{0,9}$");
        bool numeric = false;
        const auto value = record.path.toULongLong(&numeric);
        if (!app_id.match(record.path).hasMatch() || !numeric || value > 4294967295ULL)
            throw std::invalid_argument(QCoreApplication::translate("Fora.Deck", "Invalid Steam AppID").toStdString());
    } else if (kind == "system_uri") {
        static const QSet<QString> allowed{
            "ms-settings:",        "ms-settings:bluetooth",    "ms-settings:display",      "ms-settings:sound",
            "ms-settings:network", "ms-settings:appsfeatures", "ms-settings:windowsupdate"};
        if (!allowed.contains(record.path))
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck", "Unsupported Windows settings URI").toStdString());
    } else if (kind == "aumid") {
        static const QRegularExpression aumid("^[A-Za-z0-9][A-Za-z0-9._-]{0,199}![A-Za-z0-9][A-Za-z0-9._-]{0,199}$");
        if (!aumid.match(record.path).hasMatch())
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck", "Invalid application user model ID").toStdString());
    } else {
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck", "Unsupported launch target type").toStdString());
    }
}

bool discovery_inventory::unsettled(const app_record &record) const {
    // A replacement installer may publish the launcher before its new target.
    // Scope the hold to this program so stale shortcuts do not block unrelated removals.
    if (missing_targets.isEmpty() || Application::target_kind(record) == "steam")
        return false;
    if (missing_targets.contains(normalized_path(record.path)) ||
        missing_targets.contains(QFileInfo(record.path).fileName().toCaseFolded()))
        return true;
    const auto waiting = [&](const QString &source) {
        return !source.isEmpty() && missing_targets.contains(normalized_path(source));
    };
    return waiting(record.discovery_source) || std::ranges::any_of(record.discovery_sources, waiting);
}

QString Application::launch_key(const app_record &record) {
    const auto kind = target_kind(record);
    return kind + ':' +
           (file_target(record) ? launch_configuration_key(record.path, record.arguments, record.working_directory)
                                : (kind == "aumid" ? record.path.toCaseFolded() : record.path));
}

QString Application::target_key(const app_record &record) {
    const auto kind = target_kind(record);
    return kind + ':' +
           (file_target(record) ? normalized_path(record.path)
            : kind == "aumid"   ? record.path.toCaseFolded()
                                : record.path);
}

bool Application::target_available(const app_record &record) {
    try {
        validate_launch_target(record);
    } catch (const std::exception &) {
        return false;
    }
    if (file_target(record))
        return QFileInfo(record.path).isFile();
    if (target_kind(record) == "steam")
        return !record.installation_directory.isEmpty() && QFileInfo(record.installation_directory).isDir();
#ifdef Q_OS_WIN
    if (target_kind(record) == "aumid") {
        // AppsFolder exposes only installed applications and does not activate them.
        return windows_aumid_available(record.path);
    }
    const QSettings handler("HKEY_CLASSES_ROOT\\ms-settings", QSettings::NativeFormat);
    return handler.contains("URL Protocol") && QFileInfo(qEnvironmentVariable("WINDIR") + "/explorer.exe").isFile();
#else
    return false;
#endif
}

namespace {
QString existing_ancestor(const QString &path) {
    // Windows Qt cannot look up a volume from a missing path. Resolve its nearest existing ancestor.
    QFileInfo entry(path);
    while (!entry.exists()) {
        const auto parent = entry.dir().absolutePath();
        if (parent == entry.absoluteFilePath())
            break;
        entry.setFile(parent);
    }
    return entry.absoluteFilePath();
}

bool matches_location(const QStorageInfo &volume, const QStringList &location) {
    return location.size() == 2 && volume.isValid() && volume.isReady() &&
           normalized_path(volume.rootPath()) == location[0] &&
           QString::fromLatin1(volume.device().toHex()) == location[1];
}
}

bool Application::volume_unavailable(const app_record &record, const QStringList &known_volume_roots,
                                     const QVariantMap &verified_locations,
                                     QHash<QString, QStorageInfo> *const poll_volumes) {
    const auto volume_at = [poll_volumes](const QString &path) {
        if (!poll_volumes)
            return QStorageInfo(path);
        const auto cached = poll_volumes->constFind(path);
        if (cached != poll_volumes->cend())
            return *cached;
        const QStorageInfo volume(path);
        poll_volumes->insert(path, volume);
        return volume;
    };
    const auto path_volume_unavailable = [&](const QString &path) {
        if (!QFileInfo(path).isAbsolute())
            return false;
        const auto clean = normalized_path(path);
        const auto verified = verified_locations.value(clean).toStringList();
        if (verified.size() == 2 && !matches_location(volume_at(existing_ancestor(path)), verified))
            return true;

        auto roots = known_volume_roots;
#ifdef Q_OS_WIN
        if (clean.size() >= 3 && clean[1] == ':')
            roots.append(clean.left(3));
        else if (clean.startsWith("//")) {
            if (const auto end = clean.indexOf('/', clean.indexOf('/', 2) + 1); end > 2)
                roots.append(clean.left(end));
        }
#endif
        return std::ranges::any_of(roots, [&](const QString &root) {
            const auto normalized_root = normalized_path(root);
            const auto prefix = normalized_root.endsWith('/') ? normalized_root : normalized_root + '/';
            if (clean != normalized_root && !clean.startsWith(prefix))
                return false;
            const auto volume = volume_at(root);
            return !volume.isValid() || !volume.isReady() || normalized_path(volume.rootPath()) != normalized_root;
        });
    };

    const auto kind = target_kind(record);
    if (kind == "steam")
        return path_volume_unavailable(record.installation_directory) ||
               path_volume_unavailable(record.discovery_source);
    if (kind == "desktop")
        return path_volume_unavailable(record.path) || path_volume_unavailable(record.executable_path);
    return kind == "executable" && path_volume_unavailable(record.path);
}

bool Application::definitely_removed(const app_record &record, const QStringList &known_volume_roots,
                                     const QVariantMap &verified_locations) {
    return !removal_reason(record, known_volume_roots, verified_locations).isEmpty();
}

QString Application::current_steam_manifest(const app_record &record) {
    if (target_kind(record) != "steam" || !QFileInfo(record.installation_directory).isAbsolute())
        return {};
    const auto common = QFileInfo(QDir::cleanPath(record.installation_directory)).absolutePath();
    const auto steamapps = QFileInfo(common).absolutePath();
    if (QFileInfo(common).fileName().compare("common", path_case_sensitivity) ||
        QFileInfo(steamapps).fileName().compare("steamapps", path_case_sensitivity))
        return {};
    const auto expected = normalized_path(QDir(steamapps).filePath("appmanifest_" + record.path + ".acf"));
    if (normalized_path(record.discovery_source) == expected)
        return record.discovery_source;
    for (const auto &source : record.discovery_sources)
        if (normalized_path(source) == expected)
            return source;
    return {};
}

QString Application::removal_reason(const app_record &record, const QStringList &known_volume_roots,
                                    const QVariantMap &verified_locations) {
    // Shell activation failures and a missing desktop shortcut alone do not prove an uninstall.
    const auto kind = target_kind(record);
    if ((kind != "executable" && kind != "steam" && kind != "desktop") ||
        volume_unavailable(record, known_volume_roots, verified_locations))
        return {};
    const auto absent_on_local_volume = [&](const QString &text) {
        if (!QFileInfo(text).isAbsolute())
            return false;
        const QStorageInfo volume(existing_ancestor(text));
        const auto verified = verified_locations.value(normalized_path(text)).toStringList();
        // The nearest surviving parent can belong to a different disk after an unmount.
        if (!matches_location(volume, verified))
            return false;
#ifdef Q_OS_WIN
        if (GetDriveTypeW(QDir::toNativeSeparators(volume.rootPath()).toStdWString().c_str()) != DRIVE_FIXED)
            return false;
#else
        const auto type = volume.fileSystemType();
        if (type != "ext4" && type != "ext3" && type != "ext2" && type != "btrfs" && type != "xfs" && type != "zfs" &&
            type != "f2fs" && type != "ntfs3" && type != "overlay")
            return false;
#endif
        auto path = filesystem_path(text);
        std::error_code error;
        const auto status = std::filesystem::symlink_status(path, error);
        // MinGW can return file_type::none with ENOENT for a missing path.
        if (error ? error != std::errc::no_such_file_or_directory
                  : status.type() != std::filesystem::file_type::not_found)
            return false;
        // A broken symlink, inaccessible ancestor or unavailable mount must be kept.
        bool readable_parent = false;
        for (path = path.parent_path(); !path.empty();) {
            error.clear();
            const auto parent_status = std::filesystem::symlink_status(path, error);
            if (std::filesystem::is_symlink(parent_status) || (error && error != std::errc::no_such_file_or_directory))
                return false;
            if (std::filesystem::exists(parent_status)) {
                if (!std::filesystem::is_directory(parent_status))
                    return false;
                if (!readable_parent) {
                    const std::filesystem::directory_iterator readable(path, error);
                    if (error)
                        return false;
                    readable_parent = true;
                }
            }
            const auto parent = path.parent_path();
            if (parent == path)
                break;
            path = parent;
        }
        return readable_parent;
    };
    if (kind == "steam") {
        const auto source = current_steam_manifest(record);
        if (!source.isEmpty() && absent_on_local_volume(source) &&
            absent_on_local_volume(record.installation_directory))
            return QCoreApplication::translate(
                       "Fora.Deck",
                       "Steam manifest and installation folder are missing on the verified local drive: %1; %2")
                .arg(QDir::toNativeSeparators(source), QDir::toNativeSeparators(record.installation_directory));
        return {};
    }
    if (kind == "desktop") {
        if (absent_on_local_volume(record.path) && absent_on_local_volume(record.executable_path))
            return QCoreApplication::translate(
                       "Fora.Deck", "Desktop entry and executable are missing on the verified local drive: %1; %2")
                .arg(QDir::toNativeSeparators(record.path), QDir::toNativeSeparators(record.executable_path));
        return {};
    }
    if (absent_on_local_volume(record.path))
        return QCoreApplication::translate("Fora.Deck", "Application file is missing on the verified local drive: %1")
            .arg(QDir::toNativeSeparators(record.path));
    return {};
}

namespace {
// Valve KeyValues files contain escaped quoted strings, nested objects and // comments.
struct steam_node {
    QString key;
    QString value;
    QVector<steam_node> children;
};
class SteamVdfReader {
    QString text;
    qsizetype position = 0;
    const std::atomic_bool &cancelled;
    void whitespace() {
        for (;;) {
            if (cancelled.load())
                throw DiscoveryCancelled();
            while (position < text.size() && text[position].isSpace())
                ++position;
            if (text.mid(position, 2) != "//")
                return;
            while (position < text.size() && text[position] != '\n')
                ++position;
        }
    }
    QString token() {
        whitespace();
        if (position >= text.size())
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck", "Unexpected end of VDF").toStdString());
        QString result;
        if (text[position] != '"') {
            while (position < text.size() && !text[position].isSpace() && text[position] != '{' &&
                   text[position] != '}')
                result += text[position++];
            if (result.isEmpty())
                throw std::invalid_argument(
                    QCoreApplication::translate("Fora.Deck", "Invalid VDF token").toStdString());
            return result;
        }
        ++position;
        while (position < text.size()) {
            auto character = text[position++];
            if (character == '"')
                return result;
            if (character == '\\' && position < text.size()) {
                const auto escaped = text[position++];
                if (escaped == '\\' || escaped == '"')
                    character = escaped;
                else {
                    result += character;
                    character = escaped;
                }
            }
            result += character;
        }
        throw std::invalid_argument(QCoreApplication::translate("Fora.Deck", "Unterminated VDF string").toStdString());
    }
    QVector<steam_node> object(const int depth, const bool nested) {
        if (depth > 32)
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck", "VDF nesting limit exceeded").toStdString());
        QVector<steam_node> nodes;
        for (;;) {
            whitespace();
            if (position == text.size()) {
                if (nested)
                    throw std::invalid_argument(
                        QCoreApplication::translate("Fora.Deck", "Unterminated VDF object").toStdString());
                return nodes;
            }
            if (text[position] == '}') {
                if (!nested)
                    throw std::invalid_argument(
                        QCoreApplication::translate("Fora.Deck", "Unexpected VDF closing brace").toStdString());
                ++position;
                return nodes;
            }
            steam_node node;
            node.key = token();
            whitespace();
            if (position < text.size() && text[position] == '{') {
                ++position;
                node.children = object(depth + 1, true);
            } else
                node.value = token();
            nodes.append(std::move(node));
        }
    }

public:
    SteamVdfReader(QString contents, const std::atomic_bool &cancelled)
        : text(std::move(contents)), cancelled(cancelled) {
        if (text.startsWith(QChar(0xfeff)))
            text.remove(0, 1);
    }
    QVector<steam_node> read() { return object(0, false); }
};
QVector<steam_node> steam_read(const QString &path, const std::atomic_bool &cancelled) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        throw std::runtime_error(file.errorString().toStdString());
    const auto contents = file.read(8 * 1024 * 1024 + 1);
    if (contents.size() > 8 * 1024 * 1024)
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck", "Steam metadata file exceeds 8 MiB").toStdString());
    if (file.error() != QFileDevice::NoError)
        throw std::runtime_error(file.errorString().toStdString());
    return SteamVdfReader(QString::fromUtf8(contents), cancelled).read();
}
QString steam_value(const QVector<steam_node> &nodes, const QString &key) {
    for (const auto &node : nodes)
        if (node.key.compare(key, Qt::CaseInsensitive) == 0)
            return node.value;
    return {};
}

const QVector<steam_node> &steam_children(const QVector<steam_node> &nodes, const QString &key) {
    for (const auto &node : nodes)
        if (node.key.compare(key, Qt::CaseInsensitive) == 0)
            return node.children;
    static const QVector<steam_node> empty;
    return empty;
}

// appinfo.vdf versions 39-41 use binary KeyValues; version 41 interns keys in a trailing string table.
class SteamBinaryReader {
    QByteArrayView data;
    const QVector<QString> *keys;
    const std::atomic_bool &cancelled;
    qsizetype position = 0;
    qsizetype node_count = 0;

public:
    SteamBinaryReader(const QByteArrayView data, const QVector<QString> *keys, const std::atomic_bool &cancelled)
        : data(data), keys(keys), cancelled(cancelled) {}

    void skip(const qsizetype size) {
        if (size < 0 || size > data.size() - position)
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck", "Truncated Steam appinfo cache").toStdString());
        position += size;
    }

    template <typename T> T number() {
        const auto start = position;
        skip(sizeof(T));
        return qFromLittleEndian<T>(data.data() + start);
    }

    QString string() {
        const auto start = position;
        while (position < data.size() && data[position] != '\0') {
            if (position - start >= catalog_limits::text_length)
                throw std::invalid_argument(
                    QCoreApplication::translate("Fora.Deck", "Steam appinfo string is too long").toStdString());
            ++position;
        }
        skip(1);
        return QString::fromUtf8(data.data() + start, position - start - 1);
    }

    qsizetype offset() const { return position; }

    QVector<steam_node> object(const int depth = 0) {
        if (depth > 32)
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck", "Steam appinfo nesting limit exceeded").toStdString());
        QVector<steam_node> nodes;
        for (;;) {
            if (cancelled.load())
                throw DiscoveryCancelled();
            const auto type = number<quint8>();
            if (type == 8 || type == 11)
                return nodes;
            if (++node_count > 131072)
                throw std::invalid_argument(
                    QCoreApplication::translate("Fora.Deck", "Steam appinfo node limit exceeded").toStdString());
            steam_node node;
            if (keys) {
                const auto index = number<quint32>();
                if (index >= static_cast<quint64>(keys->size()))
                    throw std::invalid_argument(
                        QCoreApplication::translate("Fora.Deck", "Invalid Steam appinfo string index").toStdString());
                node.key = (*keys)[index];
            } else
                node.key = string();
            switch (type) {
            case 0:
                node.children = object(depth + 1);
                break;
            case 1:
                node.value = string();
                break;
            case 2:
                node.value = QString::number(number<qint32>());
                break;
            case 3:
            case 4:
            case 6:
                skip(4);
                break;
            case 7:
            case 10:
                skip(8);
                break;
            default:
                throw std::invalid_argument(
                    QCoreApplication::translate("Fora.Deck", "Unsupported Steam appinfo value type").toStdString());
            }
            nodes.append(std::move(node));
        }
    }
};

QHash<QString, QVector<steam_node>> steam_appinfo(const QString &path, const QSet<QString> &app_ids,
                                                  const std::atomic_bool &cancelled) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly))
        throw std::runtime_error(file.errorString().toStdString());
    // Read a bounded snapshot: Steam may be updating the cache concurrently.
    const auto data = file.read(128 * 1024 * 1024 + 1);
    if (file.error() != QFileDevice::NoError)
        throw std::runtime_error(file.errorString().toStdString());
    if (data.size() > 128 * 1024 * 1024)
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck", "Steam appinfo cache exceeds 128 MiB").toStdString());
    SteamBinaryReader reader(data, nullptr, cancelled);
    const auto magic = reader.number<quint32>();
    if (magic < 0x07564427U || magic > 0x07564429U)
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck", "Unsupported Steam appinfo cache version").toStdString());
    reader.skip(4); // Universe.
    QVector<QString> keys;
    auto entries_end = data.size();
    if (magic == 0x07564429U) {
        const auto table_offset = reader.number<quint64>();
        if (table_offset < 16 || table_offset > static_cast<quint64>(data.size()))
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck", "Invalid Steam appinfo string table offset").toStdString());
        entries_end = static_cast<qsizetype>(table_offset);
        SteamBinaryReader table(QByteArrayView(data).sliced(entries_end), nullptr, cancelled);
        const auto count = table.number<quint32>();
        if (count > 1048576 || count > static_cast<quint64>(data.size() - entries_end - 4))
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck", "Invalid Steam appinfo string table size").toStdString());
        keys.reserve(count);
        for (quint32 index = 0; index < count; ++index) {
            if (cancelled.load())
                throw DiscoveryCancelled();
            keys.append(table.string());
        }
    }
    // Neither field of an entry header may borrow bytes from the string table.
    const auto entries = QByteArrayView(data).first(entries_end);
    SteamBinaryReader records(entries, nullptr, cancelled);
    records.skip(reader.offset());
    QHash<QString, QVector<steam_node>> result;
    while (records.offset() < entries_end) {
        if (cancelled.load())
            throw DiscoveryCancelled();
        const auto app_id = records.number<quint32>();
        if (app_id == 0)
            return result;
        const auto size = records.number<quint32>();
        const qsizetype header_size = magic >= 0x07564428U ? 60 : 40;
        if (size < header_size || size > entries_end - records.offset())
            throw std::invalid_argument(
                QCoreApplication::translate("Fora.Deck", "Invalid Steam appinfo entry size").toStdString());
        const auto id = QString::number(app_id);
        if (app_ids.contains(id)) {
            SteamBinaryReader entry(entries.sliced(records.offset() + header_size, size - header_size),
                                    magic == 0x07564429U ? &keys : nullptr, cancelled);
            result.insert(id, entry.object());
        }
        records.skip(size);
    }
    throw std::invalid_argument(
        QCoreApplication::translate("Fora.Deck", "Steam appinfo cache has no footer").toStdString());
}

QString steam_local_executable(const app_record &record, const QString &value) {
    auto relative = value.trimmed();
    if (relative.startsWith('"') && relative.endsWith('"'))
        relative = relative.mid(1, relative.size() - 2);
    relative.replace('\\', '/');
    if (relative.isEmpty() || relative.contains(QChar::Null) || QDir::isAbsolutePath(relative) ||
        relative.contains(':'))
        return {};
    const auto root = QFileInfo(record.installation_directory).canonicalFilePath();
    const QFileInfo file(QDir(root).filePath(relative));
    const auto canonical = file.canonicalFilePath();
    if (root.isEmpty() || !file.isFile() || !canonical.startsWith(root + '/', path_case_sensitivity))
        return {};
#ifdef Q_OS_WIN
    if (file.suffix().compare("exe", Qt::CaseInsensitive) != 0)
        return {};
#else
    if (!file.isExecutable() && file.suffix().compare("exe", Qt::CaseInsensitive) != 0)
        return {};
#endif
    return canonical;
}

void steam_apply_metadata(app_record &record, const QVector<steam_node> &tree, const QStringList &roots) {
    const auto &app = steam_children(tree, "appinfo");
    const auto &launches = steam_children(steam_children(app, "config"), "launch");
    int best_score = -1;
    for (const auto &launch : launches) {
        const auto &config = steam_children(launch.children, "config");
        auto os_list = steam_value(config, "oslist").toLower().split(',', Qt::SkipEmptyParts);
        for (auto &os : os_list)
            os = os.trimmed();
        const auto type = steam_value(launch.children, "type");
        if (!type.isEmpty() && type.compare("default", Qt::CaseInsensitive) != 0)
            continue;
        int score = 0;
#ifdef Q_OS_WIN
        if (!os_list.isEmpty() && !os_list.contains("windows"))
            continue;
        const auto architecture = steam_value(config, "osarch");
        if (architecture == "64" && sizeof(void *) != 8)
            continue;
        score = architecture == "64" ? 1 : 0;
#else
        if (!os_list.isEmpty() && !os_list.contains("linux") && !os_list.contains("windows"))
            continue;
        // Prefer the native Linux entry, retaining Windows metadata for Proton installations.
        score = os_list.contains("linux") ? 2 : os_list.isEmpty() ? 1 : 0;
#endif
        const auto path = steam_local_executable(record, steam_value(launch.children, "executable"));
        if (!path.isEmpty() && score > best_score) {
            record.executable_path = path;
            best_score = score;
        }
    }
    const auto &common = steam_children(app, "common");
    for (const auto &root : roots) {
        // Steam's client icon is a square game icon, unlike library cover art.
        const auto hash = steam_value(common, "clienticon");
        static const QRegularExpression icon_hash("^[a-fA-F0-9]{40}$");
        if (icon_hash.match(hash).hasMatch()) {
            const auto path = QDir(root).filePath("steam/games/" + hash + ".ico");
            if (QFileInfo(path).isFile()) {
                record.icon_path = path;
                return;
            }
        }
    }
}
QStringList steam_roots() {
    QStringList roots;
#ifdef Q_OS_WIN
    roots = Application::windows_steam_roots();
#else
    for (const auto &suffix : {"/.steam/steam", "/.local/share/Steam", "/.steam/root",
                               "/.var/app/com.valvesoftware.Steam/.local/share/Steam"})
        roots.append(QDir::homePath() + suffix);
#endif
    return roots;
}

QStringList steam_libraries(const QStringList &roots, QVector<discovery_issue> &issues,
                            const std::atomic_bool &cancelled) {
    QStringList libraries;
    QSet<QString> library_keys;
    const auto add_library = [&](const QString &path) {
        const QFileInfo info(QDir::fromNativeSeparators(path));
        if (!info.isAbsolute() || !info.isDir())
            return;
        const auto key = normalized_path(info.canonicalFilePath());
        if (!library_keys.contains(key)) {
            library_keys.insert(key);
            libraries.append(info.absoluteFilePath());
        }
    };
    for (const auto &root : roots) {
        if (cancelled.load())
            return {};
        add_library(root);
        const auto folders = QDir(root).filePath("steamapps/libraryfolders.vdf");
        if (!QFileInfo::exists(folders))
            continue;
        try {
            const auto tree = steam_read(folders, cancelled);
            for (const auto &node : tree) {
                if (node.key.compare("libraryfolders", Qt::CaseInsensitive) != 0)
                    continue;
                for (const auto &entry : node.children) {
                    bool numeric = false;
                    entry.key.toUInt(&numeric);
                    if (!numeric)
                        continue;
                    add_library(entry.children.isEmpty() ? entry.value : steam_value(entry.children, "path"));
                }
            }
        } catch (const DiscoveryCancelled &) {
            return {};
        } catch (const std::exception &error) {
            issues.append({folders, QString::fromUtf8(error.what())});
        }
    }
    return libraries;
}

QVector<app_record> discover_steam_records(const QStringList &roots, QVector<discovery_issue> &issues,
                                           const std::atomic_bool &cancelled,
                                           const std::function<void(const discovery_progress &)> &progress,
                                           const QString &requested_id) {
    const auto libraries = steam_libraries(roots, issues, cancelled);
    QStringList manifests;
    for (const auto &library : libraries) {
        const QDir directory(QDir(library).filePath("steamapps"));
        if (directory.exists() && !QFileInfo(directory.absolutePath()).isReadable())
            issues.append({directory.absolutePath(), "Steam library is not readable"});
        if (!requested_id.isEmpty()) {
            const auto path = directory.filePath("appmanifest_" + requested_id + ".acf");
            if (QFileInfo(path).isFile())
                manifests.append(path);
            continue;
        }
        for (const auto &name : directory.entryList({"appmanifest_*.acf"}, QDir::Files, QDir::Name)) {
            if (cancelled.load())
                return {};
            manifests.append(directory.filePath(name));
        }
    }
    QVector<app_record> records;
    QSet<QString> app_ids;
    for (qsizetype index = 0; index < manifests.size(); ++index) {
        if (cancelled.load())
            return {};
        const auto &manifest = manifests[index];
        if (progress)
            progress({static_cast<int>(90.0 * index / manifests.size()), index, manifests.size(),
                      QCoreApplication::translate("Fora.Deck", "Checking Steam libraries")});
        try {
            const auto tree = steam_read(manifest, cancelled);
            const steam_node *state = nullptr;
            for (const auto &node : tree)
                if (node.key.compare("AppState", Qt::CaseInsensitive) == 0) {
                    state = &node;
                    break;
                }
            if (!state)
                throw std::invalid_argument(
                    QCoreApplication::translate("Fora.Deck", "Steam manifest has no AppState").toStdString());
            app_record record;
            record.target_kind = "steam";
            record.path = steam_value(state->children, "appid");
            record.name = steam_value(state->children, "name").trimmed();
            Application::validate_launch_target(record);
            const auto expected_file = "appmanifest_" + record.path + ".acf";
            if (QFileInfo(manifest).fileName() != expected_file)
                throw std::invalid_argument(
                    QCoreApplication::translate("Fora.Deck", "Steam AppID does not match manifest filename")
                        .toStdString());
            const auto directory = steam_value(state->children, "installdir");
            if (record.name.isEmpty() || record.name.size() > 256 || record.name.contains(QChar::Null) ||
                directory.isEmpty() || directory == "." || directory == ".." || directory.contains('/') ||
                directory.contains('\\') || directory.contains(QChar::Null))
                throw std::invalid_argument(
                    QCoreApplication::translate("Fora.Deck",
                                                "Steam manifest has invalid name or installation directory")
                        .toStdString());
            bool state_numeric = false;
            const auto flags = steam_value(state->children, "StateFlags").toUInt(&state_numeric);
            if (!state_numeric || (flags & 4U) == 0) {
                issues.append({manifest, QCoreApplication::translate("Fora.Deck", "Steam game is not fully installed"),
                               discovery_issue_kind::skipped});
                continue;
            }
            record.installation_directory = QDir(QFileInfo(manifest).absolutePath()).filePath("common/" + directory);
            if (!QFileInfo(record.installation_directory).isDir()) {
                issues.append({manifest,
                               QCoreApplication::translate("Fora.Deck", "Steam installation directory is unavailable"),
                               discovery_issue_kind::skipped});
                continue;
            }
            if (app_ids.contains(record.path)) {
                issues.append({manifest, QCoreApplication::translate("Fora.Deck", "Duplicate Steam AppID"),
                               discovery_issue_kind::duplicate});
                continue;
            }
            app_ids.insert(record.path);
            record.discovery_source = manifest;
            // Cached cover art is optional and is never fetched or changed by discovery.
            for (const auto &root : roots) {
                const auto icon = QDir(root).filePath("appcache/librarycache/" + record.path + "_icon.jpg");
                if (QFileInfo(icon).isFile()) {
                    record.icon_path = icon;
                    break;
                }
            }
            records.append(std::move(record));
        } catch (const DiscoveryCancelled &) {
            return {};
        } catch (const std::exception &error) {
            issues.append({manifest, QString::fromUtf8(error.what())});
        }
    }
    if (!records.isEmpty()) {
        for (const auto &root : roots) {
            const auto path = QDir(root).filePath("appcache/appinfo.vdf");
            if (!QFileInfo::exists(path))
                continue;
            try {
                const auto metadata = steam_appinfo(path, app_ids, cancelled);
                for (auto &record : records) {
                    if (cancelled.load())
                        return {};
                    if (const auto entry = metadata.constFind(record.path); entry != metadata.cend())
                        steam_apply_metadata(record, *entry, roots);
                }
            } catch (const DiscoveryCancelled &) {
                return {};
            } catch (const std::exception &error) {
                issues.append({path, QString::fromUtf8(error.what())});
            }
        }
    }
    if (progress)
        progress({90, manifests.size(), manifests.size(),
                  QCoreApplication::translate("Fora.Deck", "Steam checks complete")});
    return cancelled.load() ? QVector<app_record>{} : records;
}
} // namespace

discovery_inventory Application::discover(const bool system, const bool user, const std::atomic_bool &cancelled,
                                          const std::function<void(const discovery_progress &)> &progress) {
    return discover({system, user, {}, system || user}, cancelled, progress);
}

QStringList Application::steam_directories(const std::atomic_bool &cancelled) {
    QVector<discovery_issue> issues;
    auto libraries = steam_libraries(steam_roots(), issues, cancelled);
    for (auto &library : libraries)
        library = QDir(library).filePath("steamapps");
    return libraries;
}

QVector<app_record> Application::discover_steam(QVector<discovery_issue> &issues, const std::atomic_bool &cancelled,
                                                const std::function<void(const discovery_progress &)> &progress) {
    return discover_steam(steam_roots(), issues, cancelled, progress);
}

QVector<app_record> Application::discover_steam(const QStringList &roots, QVector<discovery_issue> &issues,
                                                const std::atomic_bool &cancelled,
                                                const std::function<void(const discovery_progress &)> &progress) {
    return discover_steam_records(roots, issues, cancelled, progress, {});
}

bool Application::resolve_steam_application(app_record &record, const QStringList &roots) {
    if (target_kind(record) != "steam")
        return false;
    validate_launch_target(record);
    QVector<discovery_issue> issues;
    const std::atomic_bool cancelled{false};
    const auto installed =
        discover_steam_records(roots.isEmpty() ? steam_roots() : roots, issues, cancelled, {}, record.path);
    if (installed.isEmpty())
        return false;
    const auto &match = installed.front();
    record.installation_directory = match.installation_directory;
    record.discovery_source = match.discovery_source;
    record.executable_path = match.executable_path;
    record.icon_path = match.icon_path;
    return true;
}

#include <QJsonDocument>
#include <QJsonObject>
#include <QSettings>
#include <QStandardPaths>
#include <QUrl>

#include "BrowserSession.h"
#include "WorkspaceTypes.h"

QString Application::browser_family(const app_record &record) {
    if (!Application::file_target(record))
        return {};
    const QFileInfo target(record.path);
#ifdef Q_OS_WIN
    if (target.suffix().compare("exe", Qt::CaseInsensitive) != 0)
        return {};
#endif
    const auto filename = target.completeBaseName().toCaseFolded();
    if (filename == "chrome" || filename.startsWith("google-chrome") || filename == "com.google.chrome")
        return "chrome";
    if (filename == "msedge" || filename.startsWith("microsoft-edge") || filename == "com.microsoft.edge")
        return "edge";
    if (filename == "brave" || filename.startsWith("brave-browser") || filename == "com.brave.browser")
        return "brave";
#ifdef Q_OS_WIN
    if (filename == "opera" || filename == "launcher") {
        const auto directories = QDir::fromNativeSeparators(target.absolutePath()).toCaseFolded().split('/');
        if (directories.contains("opera gx") || directories.contains("opera gx stable"))
            return "opera-gx";
        if (filename == "opera" || directories.contains("opera") || directories.contains("opera stable"))
            return "opera";
    }
#else
    if (filename == "opera-gx")
        return "opera-gx";
    if (filename == "opera") {
        const auto directory = target.dir().dirName();
        return directory == "opera-gx" || directory == "opera-gx-stable" ? "opera-gx" : "opera";
    }
    if (filename == "opera-stable")
        return "opera";
#endif
    if (filename.startsWith("firefox") || filename == "org.mozilla.firefox")
        return "firefox";
    return {};
}

namespace {
QString browser_data_root(const QString &family) {
#ifdef Q_OS_WIN
    if (family == "firefox")
        return qEnvironmentVariable("APPDATA") + "/Mozilla/Firefox";
    if (family == "opera" || family == "opera-gx") {
        const auto roaming = qEnvironmentVariable("APPDATA");
        if (roaming.isEmpty())
            return {};
        return roaming + (family == "opera" ? "/Opera Software/Opera Stable" : "/Opera Software/Opera GX Stable");
    }
    const auto local = qEnvironmentVariable("LOCALAPPDATA");
    if (family == "chrome")
        return local + "/Google/Chrome/User Data";
    if (family == "edge")
        return local + "/Microsoft/Edge/User Data";
    if (family == "brave")
        return local + "/BraveSoftware/Brave-Browser/User Data";
#else
    if (family == "firefox")
        return QDir::homePath() + "/.mozilla/firefox";
    const auto config = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
    if (family == "chrome")
        return config + "/google-chrome";
    if (family == "edge")
        return config + "/microsoft-edge";
    if (family == "brave")
        return config + "/BraveSoftware/Brave-Browser";
    if (family == "opera" || family == "opera-gx")
        return QDir(config).filePath(family);
#endif
    return {};
}
QString profile_argument(const QString &value) {
#ifdef Q_OS_WIN
    // CommandLineToArgvW consumes pairs of backslashes before a literal or closing quote.
    QString escaped;
    qsizetype slashes = 0;
    for (const auto c : value) {
        if (c == '\\') {
            ++slashes;
            continue;
        }
        escaped += QString(c == '"' ? 2 * slashes + 1 : slashes, '\\');
        slashes = 0;
        escaped += c;
    }
    escaped += QString(2 * slashes, '\\');
#else
    auto escaped = value;
    escaped.replace('\\', "\\\\").replace('"', "\\\"");
#endif
    return '"' + escaped + '"';
}
}

QVector<launch_profile> Application::launch_modes(const app_record &record) {
    const auto family = browser_family(record);
    if (family.isEmpty())
        return {};
    return {{"normal", QCoreApplication::translate("Fora.Deck", "Normal window"), "normal", {}},
            {"private",
             family == "edge" ? QCoreApplication::translate("Fora.Deck", "InPrivate window")
                              : QCoreApplication::translate("Fora.Deck", "Private window"),
             "private",
             {}}};
}

QVector<launch_profile> Application::launch_profiles(const app_record &record) {
    auto profiles = launch_modes(record);
    if (profiles.isEmpty())
        return {};
    const auto mode_count = profiles.size();
    const auto family = browser_family(record);
    const auto root = browser_data_root(family);
    if (root.isEmpty())
        return profiles;
    if (family == "firefox") {
        const auto metadata = root + "/profiles.ini";
        if (QFileInfo(metadata).size() > 8 * 1024 * 1024)
            return profiles;
        QSettings settings(metadata, QSettings::IniFormat);
        for (const auto &group : settings.childGroups()) {
            if (!group.startsWith("Profile"))
                continue;
            settings.beginGroup(group);
            const auto path = settings.value("Path").toString();
            const auto name = settings.value("Name").toString();
            const bool relative = settings.value("IsRelative", 1).toInt() != 0;
            settings.endGroup();
            const auto directory = relative ? QDir(root).absoluteFilePath(path) : path;
            if (path.isEmpty() || !QFileInfo(directory).isDir())
                continue;
            if (profiles.size() >= 128)
                break;
            profiles.append({"profile:" + directory, name.isEmpty() ? QFileInfo(directory).fileName() : name, "user",
                             record.icon_path});
        }
    } else {
        QFile state(root + "/Local State");
        if (state.open(QIODevice::ReadOnly) && state.size() <= 8 * 1024 * 1024) {
            const auto cache = QJsonDocument::fromJson(state.readAll())
                                   .object()
                                   .value("profile")
                                   .toObject()
                                   .value("info_cache")
                                   .toObject();
            for (auto item = cache.begin(); item != cache.end(); ++item) {
                const auto directory = item.key();
                // Chromium profile directories are single path components, never arbitrary paths.
                if (directory.isEmpty() || directory == "." || directory == ".." || directory.contains('/') ||
                    directory.contains('\\') || !QFileInfo(QDir(root).filePath(directory)).isDir())
                    continue;
                const auto info = item.value().toObject();
                const auto name = info.value("name").toString(directory);
                auto icon = QDir(root).filePath(directory + "/" + info.value("gaia_picture_file_name").toString());
                if (!QFileInfo(icon).isFile())
                    icon = record.icon_path;
                if (profiles.size() >= 128)
                    break;
                profiles.append({"profile:" + directory, name, "user", icon});
            }
        }
        if ((family == "opera" || family == "opera-gx") && profiles.size() == mode_count) {
            const QDir data(root);
            const bool has_default_directory = QFileInfo(data.filePath("Default")).isDir();
            if (has_default_directory)
                profiles.append(
                    {"profile:Default", QCoreApplication::translate("Fora.Deck", "Default"), "user", record.icon_path});
            // Older Opera profiles store the session directly in the data root.
            if (QFileInfo(data.filePath("Sessions")).isDir()) {
                const auto name = has_default_directory ? QCoreApplication::translate("Workspaces", "Browser default")
                                                        : QCoreApplication::translate("Fora.Deck", "Default");
                profiles.append({"profile:.", name, "user", record.icon_path});
            }
        }
    }
    return profiles;
}

QString foradeck::firefox_workspace_profile(const app_record &browser, const QString &profile) {
    if (Application::browser_family(browser) != "firefox")
        return {};
    QSet<QString> candidates;
    for (const auto &option : Application::launch_profiles(browser)) {
        if (!option.id.startsWith("profile:") || (!profile.isEmpty() && profile != option.id))
            continue;
        const auto path = QFileInfo(option.id.mid(8)).canonicalFilePath();
        if (!path.isEmpty())
            candidates.insert(path);
    }
    if (!profile.isEmpty() || candidates.size() < 2)
        return candidates.size() == 1 ? *candidates.cbegin() : QString{};

    // Do not guess which installation's default profile receives a forwarded request.
    const QDir root(browser_data_root("firefox"));
    QSettings settings(root.filePath("profiles.ini"), QSettings::IniFormat);
    QString selected;
    for (const auto &group : settings.childGroups()) {
        if (!group.startsWith("Install"))
            continue;
        const auto path = settings.value(group + "/Default").toString();
        const auto directory = QFileInfo(root.filePath(path)).canonicalFilePath();
        if (path.isEmpty() || !candidates.contains(directory) || (!selected.isEmpty() && selected != directory))
            return {};
        selected = directory;
    }
    return selected;
}

QString foradeck::workspace_browser_profile(const app_record &browser, const QString &profile) {
    const auto family = Application::browser_family(browser);
    const auto requested = profile == "normal" || profile == "configured" ? QString{} : profile;
    if (family == "firefox")
        return firefox_workspace_profile(browser, requested);
    const auto root = browser_data_root(family);
    if (root.isEmpty())
        return {};
    QSet<QString> candidates;
    for (const auto &option : Application::launch_profiles(browser)) {
        if (!option.id.startsWith("profile:") || (!requested.isEmpty() && requested != option.id))
            continue;
        const auto candidate = QFileInfo(QDir(root).filePath(option.id.mid(8))).canonicalFilePath();
        if (!candidate.isEmpty())
            candidates.insert(candidate);
    }
    // Chromium can reopen multiple profiles; without an explicit choice, do not infer one from history.
    return candidates.size() == 1 ? *candidates.cbegin() : QString{};
}

QVector<browser_capture_window> foradeck::saved_browser_windows(const app_record &browser, const QString &profile,
                                                                const std::stop_token stop, const bool latest_only) {
    const auto family = Application::browser_family(browser);
    const auto root = browser_data_root(family);
    if (root.isEmpty() || stop.stop_requested())
        return {};
    QVector<std::pair<QString, QString>> directories;
    for (const auto &option : Application::launch_profiles(browser)) {
        if (!option.id.startsWith("profile:") || (!profile.isEmpty() && option.id != profile))
            continue;
        const auto name = option.id.mid(8);
        directories.emplaceBack(option.id, family == "firefox" ? name : QDir(root).filePath(name));
    }
    return read_browser_profiles(directories, family, stop, latest_only);
}

QString foradeck::browser_devtools_file(const app_record &browser) {
    const auto family = Application::browser_family(browser);
    if (family.isEmpty() || family == "firefox")
        return {};
    const auto root = browser_data_root(family);
    return root.isEmpty() ? QString{} : QDir(root).filePath("DevToolsActivePort");
}

bool Application::requires_fresh_launch(const app_record &record) {
    if (browser_family(record).isEmpty())
        return false;
    static const QRegularExpression mode_argument(
        "(?:^|\\s)[\"']?(?:--(?:incognito|inprivate|guest|app(?:-id)?|no-startup-window|profile-directory|"
        "user-data-dir)|--?private(?:-window)?|-(?:P|profile|no-remote))(?=[=\\s\"']|$)");
    return mode_argument.match(configured_arguments(record)).hasMatch();
}

bool Application::valid_launch_profile_id(const QString &profile) {
    if (profile.size() > catalog_limits::text_length)
        return false;
    for (const auto character : profile)
        if (character.isNull() || character.category() == QChar::Other_Control)
            return false;
    return profile.isEmpty() || profile == "configured" || profile == "normal" || profile == "private" ||
           (profile.startsWith("profile:") && profile.size() > 8);
}

app_record Application::with_arguments(const app_record &record, const QStringList &arguments) {
    if (!file_target(record) || arguments.size() > 256
#ifdef Q_OS_WIN
        || !record.path.endsWith(".exe", Qt::CaseInsensitive)
#endif
    )
        throw std::invalid_argument("Unsupported one-time launch target or argument count");
    auto result = record;
    result.arguments.clear();
    for (const auto &argument : arguments) {
        if (argument.contains(QChar::Null) || argument.size() > catalog_limits::text_length)
            throw std::invalid_argument("Invalid one-time argument");
        if (!result.arguments.isEmpty())
            result.arguments += ' ';
        result.arguments += profile_argument(argument);
        if (record.path.size() + result.arguments.size() + 4 > catalog_limits::text_length)
            throw std::invalid_argument("One-time command line is too long");
    }
    return result;
}

app_record Application::with_launch_profile(const app_record &record, const QString &profile) {
    auto result = record;
    if (profile.isEmpty() || profile == "configured")
        return result;
    const auto profiles = launch_profiles(record);
    const auto found = std::ranges::find(profiles, profile, &launch_profile::id);
    if (found == profiles.cend())
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck", "The selected browser profile is unavailable.").toStdString());
    const auto family = browser_family(record);
    // Existing custom mode/profile arguments remain intact unless the user chooses a conflicting mode.
    if (requires_fresh_launch(record))
        throw std::invalid_argument(
            QCoreApplication::translate("Fora.Deck", "This configuration already specifies a browser mode or profile. "
                                                     "Use its configured launch or edit its arguments.")
                .toStdString());
    QString arguments;
    if (profile == "private")
        arguments = family == "firefox" ? "-private-window" : family == "edge" ? "--inprivate" : "--incognito";
    else if (profile.startsWith("profile:") && profile != "profile:.") {
        const auto directory = profile.mid(8);
        arguments = family == "firefox" ? "-no-remote -profile " + profile_argument(directory)
                                        : "--profile-directory=" + profile_argument(directory);
    } else
        arguments = family == "firefox" ? "-new-window about:blank" : "--new-window";
    result.arguments = arguments + (record.arguments.isEmpty() ? QString{} : ' ' + record.arguments);
    result.default_launch_profile.clear();
    return result;
}

void Application::validate_workspace_browser_arguments(const app_record &record) {
    static const QRegularExpression end_of_options("(?:^|\\s)[\"']?--(?=[=\\s\"']|$)");
    if (!record.arguments.trimmed().isEmpty() || requires_fresh_launch(record) ||
        end_of_options.match(configured_arguments(record)).hasMatch())
        throw std::invalid_argument(
            QCoreApplication::translate("BrowserSet", "Choose a browser entry without custom launch arguments.")
                .toStdString());
}

app_record Application::with_workspace_browser_set(const app_record &record, const QString &profile,
                                                   const workspace_browser_set &set) {
    if (const auto issue = foradeck::workspace_browser_set_issue(set); !issue.isEmpty())
        throw std::invalid_argument(issue.toStdString());
    const auto family = browser_family(record);
    if (family.isEmpty())
        throw std::invalid_argument(
            QCoreApplication::translate("Workspaces", "Choose a supported browser from the library.").toStdString());
    validate_workspace_browser_arguments(record);
    auto result = with_launch_profile(record, profile);
    if (family == "firefox") {
        // Firefox forwards to the selected profile. The removed no-remote flag can consume the first link.
        if (profile.startsWith("profile:"))
            result.arguments = "-profile " + profile_argument(profile.mid(8));
        if (set.private_window && set.urls.size() != 1)
            throw std::invalid_argument(
                QCoreApplication::translate("Workspaces", "Firefox can open one link per private browser set.")
                    .toStdString());
        if (set.private_window)
            result.arguments += " -private-window";
        else if (set.urls.size() == 1)
            result.arguments += " -new-window";
    } else {
        result.arguments += " --new-window";
        if (set.private_window)
            result.arguments += family == "edge" ? " --inprivate" : " --incognito";
    }
    for (const auto &address : set.urls)
        result.arguments += ' ' + profile_argument(QString::fromLatin1(QUrl(address, QUrl::StrictMode).toEncoded()));
    if (result.arguments.size() + record.path.size() > 30000)
        throw std::invalid_argument(
            QCoreApplication::translate("Workspaces", "These links are too long to open together. Split the set.")
                .toStdString());
    result.default_launch_profile.clear();
    return result;
}
