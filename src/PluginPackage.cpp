#include <algorithm>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QStringDecoder>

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
