#ifndef FORADECK_PATH_HELPERS_H
#define FORADECK_PATH_HELPERS_H

#include <filesystem>
#include <QDir>
#include <QFileInfo>
#include <QString>

inline std::filesystem::path filesystem_path(const QString &path) {
#ifdef Q_OS_WIN
    return std::filesystem::path(path.toStdWString());
#else
    const auto utf8 = path.toUtf8();
    return std::filesystem::path(utf8.constData());
#endif
}

inline QString path_text(const std::filesystem::path &path) {
    const auto utf8 = path.u8string();
    return QString::fromUtf8(reinterpret_cast<const char *>(utf8.data()), static_cast<qsizetype>(utf8.size()));
}

inline QString normalized_path(const QString &path) {
    const auto normalized = QDir::cleanPath(QDir::fromNativeSeparators(path));
#ifdef Q_OS_WIN
    return normalized.toCaseFolded();
#else
    return normalized;
#endif
}

inline constexpr Qt::CaseSensitivity path_case_sensitivity =
#ifdef Q_OS_WIN
    Qt::CaseInsensitive;
#else
    Qt::CaseSensitive;
#endif

inline QString replace_path_root(const QString &path, const QString &old_root, const QString &new_root) {
    if (path.isEmpty() || old_root.isEmpty())
        return path;
    const auto clean = QDir::cleanPath(QDir::fromNativeSeparators(path));
    if (clean.compare(old_root, path_case_sensitivity) == 0)
        return new_root;
    const auto prefix = old_root.endsWith('/') ? old_root : old_root + '/';
    if (!clean.startsWith(prefix, path_case_sensitivity))
        return path;
    return QDir(new_root).filePath(clean.mid(prefix.size()));
}

inline bool regular_update_target(const QString &path) {
    const QFileInfo target(path);
    return target.isFile() && normalized_path(target.canonicalFilePath()) == normalized_path(path);
}

inline QString effective_working_directory(const QString &path, const QString &directory,
                                           const bool use_default_directory = true) {
#ifdef Q_OS_WIN
    // Some shortcuts incorrectly store the target EXE as their working directory.
    if ((directory.isEmpty() && use_default_directory) ||
        (!directory.isEmpty() && normalized_path(directory) == normalized_path(path)))
        return QFileInfo(path).absolutePath();
#else
    Q_UNUSED(path)
    Q_UNUSED(use_default_directory)
#endif
    return directory;
}

inline QString launch_configuration_key(const QString &path, const QString &arguments, const QString &directory,
                                        const bool use_default_directory = true) {
    // Length prefixes keep arguments containing separators unambiguous.
    const auto part = [](const QString &value) { return QString::number(value.size()) + ':' + value; };
    const auto effective_directory = effective_working_directory(path, directory, use_default_directory);
    return part(normalized_path(path)) + part(arguments) +
           part(effective_directory.isEmpty() ? QString{} : normalized_path(effective_directory));
}

#endif
