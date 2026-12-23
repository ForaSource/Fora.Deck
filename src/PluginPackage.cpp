#include <algorithm>
#include <QBuffer>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QImageReader>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QStringDecoder>
#include <QtEndian>

#include "PluginPackage.h"

namespace {
using namespace foradeck;
constexpr qint64 manifest_limit = 64 * 1024;
constexpr qint64 script_limit = 1024 * 1024;
constexpr qint64 library_limit = 32 * script_limit;

QString message(const char *text) {
    return QCoreApplication::translate("Fora.Deck", text);
}

QByteArray package_file(const QDir &directory, const QString &name, const qint64 limit) {
    const QFileInfo entry(directory.filePath(name));
    if (entry.isSymLink() || !entry.isFile() || entry.canonicalPath() != directory.absolutePath())
        return {};
    QFile file(entry.filePath());
    if (!file.open(QIODevice::ReadOnly))
        return {};
    auto content = file.read(limit + 1);
    if (content.isEmpty() || content.size() > limit || file.error() != QFileDevice::NoError)
        return {};
    return content;
}

// Drop ancillary metadata before Qt can inflate compressed text or color profiles.
// Retain palette transparency. Only static icons are supported.
QByteArray static_png(QByteArrayView bytes) {
    constexpr QByteArrayView signature("\x89PNG\r\n\x1a\n", 8);
    if (!bytes.startsWith(signature))
        return {};
    QByteArray png(signature.data(), signature.size());
    bytes = bytes.sliced(signature.size());
    while (bytes.size() >= 12) {
        const qint64 length = qFromBigEndian<quint32>(bytes.data());
        if (length > bytes.size() - 12)
            return {};
        const auto type = bytes.sliced(4, 4);
        if (type == "acTL" || type == "fcTL" || type == "fdAT")
            return {};
        if (type.front() < 'a' || type.front() > 'z' || type == "tRNS")
            png.append(bytes.data(), length + 12);
        bytes = bytes.sliced(length + 12);
        if (type == "IEND")
            return length == 0 && bytes.isEmpty() ? png : QByteArray{};
    }
    return {};
}
}

QImage foradeck::plugin_icon_image(const QString &source) {
    constexpr QLatin1StringView prefix("data:image/png;base64,");
    constexpr auto encoded_limit = ((plugin_icon_bytes + 2) / 3) * 4;
    if (source.size() > prefix.size() + encoded_limit || !source.startsWith(prefix))
        return {};
    const auto encoded = QStringView(source).sliced(prefix.size()).toLatin1();
    const auto data = QByteArray::fromBase64Encoding(encoded, QByteArray::AbortOnBase64DecodingErrors);
    if (!data || data.decoded.size() > plugin_icon_bytes || data.decoded.toBase64() != encoded)
        return {};
    auto png = static_png(data.decoded);
    if (png.isEmpty())
        return {};
    QBuffer buffer(&png);
    buffer.open(QIODevice::ReadOnly);
    QImageReader reader(&buffer, "png");
    reader.setAutoDetectImageFormat(false);
    const auto size = reader.size();
    if (size.isEmpty() || size.width() > plugin_icon_size || size.height() > plugin_icon_size)
        return {};
    return reader.read();
}

bool foradeck::valid_plugin_id(const QString &id) {
    static const QRegularExpression pattern(R"(\A[a-z0-9]+(?:[.-][a-z0-9]+)*\z)");
    return id.size() <= 80 && pattern.match(id).hasMatch();
}

bool foradeck::valid_plugin_text(const QString &text, const qsizetype limit, const bool multiline) {
    if (text.size() > limit || !text.isValidUtf16() || text.trimmed().isEmpty() || (multiline && text.count('\n') > 8))
        return false;
    // Lengths use UTF-16 units, but format controls can be supplementary Unicode characters.
    return std::ranges::none_of(text.toUcs4(), [multiline](char32_t codepoint) {
        const auto category = QChar::category(codepoint);
        return category == QChar::Other_Format || category == QChar::Separator_Line ||
               category == QChar::Separator_Paragraph ||
               (category == QChar::Other_Control && !(multiline && codepoint == U'\n'));
    });
}

foradeck::plugin_package foradeck::parse_plugin_manifest(const QByteArray &manifest_bytes, bool source_template) {
    plugin_package result;
    if (manifest_bytes.size() > manifest_limit || !manifest_bytes.isValidUtf8()) {
        result.error = message("Invalid plugin manifest.");
        return result;
    }
    const auto manifest = QJsonDocument::fromJson(manifest_bytes).object();
    result.id = manifest.value("id").toString();
    result.name = manifest.value("name").toString().trimmed();
    result.version = manifest.value("version").toString().trimmed();
    const auto kind = manifest.value("kind").toString();
    if (!valid_plugin_id(result.id) || !valid_plugin_text(result.name, 120) || !valid_plugin_text(result.version, 32) ||
        (kind != "js" && kind != "cpp")) {
        result.error = message("Invalid plugin manifest.");
        return result;
    }
    for (const auto &[key, target] :
         {std::pair{"name_ru", &result.name_ru}, std::pair{"theme_name", &result.theme_name},
          std::pair{"theme_name_ru", &result.theme_name_ru}}) {
        const auto value = manifest.value(QLatin1String(key));
        if (value.isUndefined())
            continue;
        const auto name = value.toString().trimmed();
        if (!valid_plugin_text(name, 120)) {
            result.error = message("Invalid plugin manifest.");
            return result;
        }
        *target = name;
    }
    if (manifest.value("api_version").toInt(-1) != plugin_api_version) {
        result.error = message("This plugin requires a different API version.");
        return result;
    }
    if (manifest.contains("icon")) {
        result.icon = plugin_icon_image(manifest.value("icon").toString());
        if (result.icon.isNull()) {
            result.error = message("Invalid plugin manifest.");
            return result;
        }
    }
    result.kind = kind == "js" ? plugin_kind::javascript : plugin_kind::native;
    if (result.kind == plugin_kind::native &&
        manifest.value("abi").toString() != (source_template ? "@foradeck_plugin_abi@" : FORADECK_PLUGIN_ABI)) {
        result.error = message("This C++ plugin was not built for this Fora.Deck ABI.");
    }
    return result;
}

namespace {
plugin_package inspect_package(const QString &manifest_path, QByteArray *entry_bytes = nullptr) {
    const QFileInfo manifest_file(manifest_path);
    const auto directory = manifest_file.absoluteDir();
    const bool valid_path = manifest_file.isAbsolute() &&
                            QFileInfo(directory.absolutePath()).canonicalFilePath() == directory.absolutePath();
    const auto manifest_bytes =
        valid_path ? package_file(directory, manifest_file.fileName(), manifest_limit) : QByteArray{};
    auto result = parse_plugin_manifest(manifest_bytes);
    result.manifest_path = manifest_path;
    if (!result.error.isEmpty())
        return result;
    const auto bytes = package_file(directory, plugin_entry_name(result.kind),
                                    result.kind == plugin_kind::javascript ? script_limit : library_limit);
    QStringDecoder utf8(QStringDecoder::Utf8);
    if (result.kind == plugin_kind::javascript) {
        const QString decoded = utf8(bytes);
        if (decoded.contains(QChar::Null)) {
            result.error = message("Missing or invalid plugin entry.");
            return result;
        }
    }
    if (bytes.isNull() || utf8.hasError()) {
        result.error = message("Missing or invalid plugin entry.");
        return result;
    }
    QCryptographicHash digest(QCryptographicHash::Sha256);
    digest.addData(QByteArray::number(manifest_bytes.size()));
    digest.addData(QByteArrayView(":", 1));
    digest.addData(manifest_bytes);
    digest.addData(bytes);
    result.digest = digest.result();
    if (entry_bytes)
        *entry_bytes = bytes;
    return result;
}
}

QString foradeck::plugin_package::display_name(const QString &language) const {
    return language == "ru" && !name_ru.isEmpty() ? name_ru : name;
}

QString foradeck::plugin_package::theme_display_name(const QString &language) const {
    if (language == "ru" && !theme_name_ru.isEmpty())
        return theme_name_ru;
    return theme_name.isEmpty() ? display_name(language) : theme_name;
}

QString foradeck::plugin_entry_name(const plugin_kind kind) {
    if (kind == plugin_kind::javascript)
        return QStringLiteral("main.js");
#ifdef Q_OS_WIN
    return QStringLiteral("plugin.dll");
#else
    return QStringLiteral("plugin.so");
#endif
}

foradeck::plugin_package foradeck::read_plugin_package(const QString &manifest_path) {
    return inspect_package(manifest_path);
}

QVector<foradeck::plugin_package> foradeck::scan_plugin_packages(const QString &profile_directory,
                                                                 const QStringList &external_manifests) {
    QStringList manifest_paths;
    const auto profile_path = QFileInfo(profile_directory).canonicalFilePath();
    if (!profile_path.isEmpty()) {
        const QFileInfo addons(QDir(profile_path).filePath("addons"));
        if (addons.isDir() && !addons.isSymLink() && addons.canonicalPath() == profile_path) {
            const auto directories =
                QDir(addons.filePath()).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks);
            for (const auto &directory : directories)
                if (directory.canonicalPath() == addons.filePath())
                    manifest_paths.append(QDir(directory.filePath()).filePath("manifest.json"));
        }
    }
    manifest_paths.append(external_manifests);

    QVector<plugin_package> packages;
    QHash<QString, qsizetype> ids;
    QSet<QString> seen_paths;
    for (const auto &path : manifest_paths) {
        if (seen_paths.contains(path))
            continue;
        seen_paths.insert(path);
        auto package = inspect_package(path);
        if (valid_plugin_id(package.id)) {
            const auto prior = ids.constFind(package.id);
            if (prior == ids.cend()) {
                ids.insert(package.id, packages.size());
            } else {
                package.error = message("Duplicate plugin identifier.");
                packages[*prior].error = package.error;
            }
        }
        packages.append(std::move(package));
    }
    return packages;
}

QByteArray foradeck::verified_plugin_entry(const plugin_package &package) {
    if (!package.error.isEmpty() || package.digest.isEmpty())
        return {};
    QByteArray bytes;
    const auto current = inspect_package(package.manifest_path, &bytes);
    return current.id == package.id && current.digest == package.digest ? bytes : QByteArray{};
}
