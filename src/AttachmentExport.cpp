#include <algorithm>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QScopeGuard>
#include <QStorageInfo>
#include <utility>
#ifdef FORADECK_ENABLE_ZIP
#include <miniz.h>
#endif

#include "ArchiveStorage.h"
#include "AttachmentExport.h"
#include "FileManager.h"
#include "PathHelpers.h"

namespace {
using namespace attachment_export;

QString unique_name(const QString &path, QSet<QString> &used) {
    const QFileInfo original(path);
    auto name = original.fileName();
    if (!archive::storage::safe_relative(name))
        return {};
    for (int suffix = 2; used.contains(name.normalized(QString::NormalizationForm_C).toCaseFolded()); ++suffix) {
        const auto extension = original.suffix();
        name = original.completeBaseName() + QStringLiteral(" (%1)").arg(suffix);
        if (!extension.isEmpty())
            name.append('.').append(extension);
    }
    used.insert(name.normalized(QString::NormalizationForm_C).toCaseFolded());
    return archive::storage::safe_relative(name) && name.toUtf8().size() <= 255 ? name : QString{};
}

// A file that was verified at the start of a long export may change before the last copy
// finishes. Reject unexpected entries as well, including hidden files and symbolic links.
bool verify_folder(const archive::folder &folder, QHash<QString, archive::revision> expected,
                   const archive::control &job) {
    const auto before = archive::storage::inspect_space(folder.path, true).revision;
    if (!before.valid() || !archive::available(folder))
        return false;
    std::error_code error;
    std::filesystem::directory_iterator next(filesystem_path(folder.path), error);
    const std::filesystem::directory_iterator end;
    for (; !error && next != end; next.increment(error)) {
        if (job.stopped())
            return false;
        const auto native = next->path().filename();
        const auto name = path_text(native);
        const auto stamp = expected.take(name);
        if (!stamp.valid() || filesystem_path(name) != native ||
            archive::storage::inspect_file(QDir(folder.path).filePath(name)) != stamp)
            return false;
    }
    return !error && expected.isEmpty() && archive::available(folder) &&
           archive::storage::inspect_space(folder.path, true).revision == before;
}

#ifdef FORADECK_ENABLE_ZIP
bool create_zip(const plan &selected, const archive::control &job) {
    mz_zip_archive zip{};
    if (!mz_zip_writer_init_heap(&zip, 0, 0))
        return false;
    const auto end = qScopeGuard([&] { mz_zip_writer_end(&zip); });
    for (qsizetype i = 0; i < selected.files.size(); ++i) {
        const auto &item = selected.files.at(i);
        QFile input(item.path);
        if (job.stopped() || !archive::storage::open_current(input, item.stamp))
            return false;
        const auto bytes = input.read(item.stamp.size);
        if (bytes.size() != item.stamp.size || input.error() != QFile::NoError ||
            !archive::storage::unchanged(input, item.path, item.stamp) || job.stopped() ||
            !mz_zip_writer_add_mem(&zip, selected.names.at(i).toUtf8().constData(), bytes.constData(),
                                   static_cast<size_t>(bytes.size()), MZ_BEST_SPEED))
            return false;
        if (job.progress)
            job.progress(item.path, bytes.size());
    }
    void *bytes = nullptr;
    size_t size = 0;
    if (job.stopped() || !mz_zip_writer_finalize_heap_archive(&zip, &bytes, &size))
        return false;
    const auto cleanup = qScopeGuard([&] { mz_free(bytes); });
    const auto data = QByteArray::fromRawData(static_cast<const char *>(bytes), static_cast<qsizetype>(size));
    return archive::available(selected.parent) && std::ranges::all_of(selected.files, current) &&
           archive::storage::store_bytes(selected.parent, selected.name, data, job);
}
#endif
}

bool attachment_export::current(const selection &file) {
    // A clipboard PNG can be on tmpfs, which must stay outside the searchable and backup volumes.
    // The local file revision includes the device and inode on Linux, including on memory filesystems.
    return file.stamp.valid() && (!file.volume.isEmpty() || QStorageInfo(file.path).fileSystemType() == "tmpfs") &&
           FileManager::content_volume(file.path) == file.volume &&
           archive::storage::inspect_file(file.path) == file.stamp;
}

bool attachment_export::zip_available() {
#ifdef FORADECK_ENABLE_ZIP
    return true;
#else
    return false;
#endif
}

QString attachment_export::plan::destination() const {
    return QDir(parent.path).filePath(name);
}

attachment_export::plan attachment_export::prepare(const QVector<selection> &files, const QString &parent,
                                                   const QString &name, bool zip) {
    plan result;
    result.parent = archive::inspect_folder(parent);
    result.zip = zip;
    result.name = name.trimmed();
    if (zip && !result.name.isEmpty() && !result.name.endsWith(".zip", Qt::CaseInsensitive))
        result.name += ".zip";
    if (files.isEmpty() || files.size() > max_files || !result.parent.valid() || result.name.contains('/') ||
        !archive::storage::free_path(result.parent, result.name) || result.name.toUtf8().size() > 255) {
        result.error = QCoreApplication::translate(
            "Fora.Deck", "Choose a new name in an available folder. Nothing will be replaced.");
        return result;
    }
    QSet<QString> used;
    for (const auto &file : files) {
        const auto output_name = unique_name(file.path, used);
        if (!current(file) || output_name.isEmpty() || qAddOverflow(result.total, file.stamp.size, &result.total)) {
            result.error =
                QCoreApplication::translate("Fora.Deck", "Check the file name and availability of %1.").arg(file.path);
            return result;
        }
        result.names.append(output_name);
    }
    if (zip && (!zip_available() || result.total > max_zip_bytes)) {
        result.error =
            QCoreApplication::translate("Fora.Deck", "ZIP is unavailable for this set. Create a folder instead.");
        return result;
    }
    const auto available = QStorageInfo(result.parent.path).bytesAvailable();
    if (available >= 0 && result.total > available) {
        result.error = QCoreApplication::translate("Fora.Deck", "Not enough free space. The original is unchanged.");
        return result;
    }
    result.files = files;
    return result;
}

attachment_export::outcome attachment_export::write(const plan &selected, const archive::control &job) {
    outcome output;
    if (!selected.error.isEmpty()) {
        output.error = selected.error;
        return output;
    }
    const auto fresh = prepare(selected.files, selected.parent.path, selected.name, selected.zip);
    if (!fresh.error.isEmpty() || fresh.parent != selected.parent || fresh.names != selected.names ||
        fresh.name != selected.name || fresh.total != selected.total || job.stopped()) {
        output.error = fresh.error.isEmpty()
                           ? QCoreApplication::translate("Fora.Deck",
                                                         "The selection or destination changed. Review the set again.")
                           : fresh.error;
        return output;
    }
    output.path = selected.destination();
    output.error =
        QCoreApplication::translate("Fora.Deck", "Export did not finish. Check the destination before retrying.");
    if (selected.zip) {
#ifdef FORADECK_ENABLE_ZIP
        if (!create_zip(selected, job))
            return output;
        output.copied = selected.files.size();
#else
        return output;
#endif
    } else {
        // Use an exclusive mkdir; an existing directory must never become part of a new handoff.
        const auto permissions = QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner;
        if (!archive::available(selected.parent) || !QDir().mkdir(output.path, permissions))
            return output;
        const auto target = archive::inspect_folder(output.path);
        if (!target.valid() || target.volume != selected.parent.volume || !archive::available(selected.parent))
            return output;
        QHash<QString, archive::revision> expected;
        for (qsizetype i = 0; i < selected.files.size(); ++i) {
            const auto &file = selected.files.at(i);
            archive::entry item;
            item.path = file.path;
            item.original = file.stamp;
            item.destination = QDir(target.path).filePath(selected.names.at(i));
            if (job.stopped() || !current(file) ||
                !archive::storage::copy_attachment(target, item, selected.names.at(i), job)) {
                if (!item.reason.isEmpty())
                    output.error = item.reason;
                return output;
            }
            expected.insert(selected.names.at(i), item.other);
            ++output.copied;
        }
        if (!std::ranges::all_of(selected.files, current) || !verify_folder(target, std::move(expected), job))
            return output;
    }
    if (job.stopped() || !archive::available(selected.parent))
        return output;
    output.complete = true;
    output.error.clear();
    return output;
}
