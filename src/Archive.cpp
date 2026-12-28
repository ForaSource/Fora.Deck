#include <algorithm>
#include <array>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QImage>
#include <QMap>
#include <QRegularExpression>
#include <QSettings>
#include <QStorageInfo>
#include <utility>

#include "Archive.h"
#include "ArchiveStorage.h"
#include "ContentWorker.h"
#include "PathHelpers.h"
#include "PhotoAlbums.h"

namespace archive {
namespace {
QStringList paths(const QStringList &values) {
    QStringList result;
    QSet<QString> seen;
    for (const auto &path : values) {
        if (path.isEmpty() || !QFileInfo(path).isAbsolute() || path.contains(QChar::Null))
            continue;
        const auto name = normalized_path(path);
        if (!seen.contains(name)) {
            result.append(QDir::cleanPath(QDir::fromNativeSeparators(path)));
            seen.insert(name);
        }
    }
    return result;
}

void warn(report &result, const QString &path) {
    result.partial = true;
    if (result.warnings.size() < 32)
        result.warnings.append(path);
}

QString edition_key(const QString &path) {
    static const QRegularExpression suffix(
        R"((?:[-_ .]+(?:v\d+|edited|copy|копия|черновик|final|draft|итог|small|compressed|\(\d+\)))+$)");
    return QFileInfo(path).completeBaseName().normalized(QString::NormalizationForm_C).toCaseFolded().remove(suffix);
}

// A year can occur at any depth, for example Scans/Family/1998/Beach.
class ExistingYears {
    QHash<QString, QString> locations;
    QSet<QString> existing;

    static bool year(const QString &name) {
        return name.size() == 4 && name.toInt() >= 1800 && name.toInt() <= QDate::currentDate().year();
    }

public:
    ExistingYears(const folder &target, const QStringList &directories) {
        const auto root = QFileInfo(target.path).fileName();
        if (year(root))
            locations.insert(root, target.path);
        for (const auto &directory : directories) {
            const auto leaf = directory.section('/', -1);
            if (!year(leaf))
                continue;
            existing.insert(normalized_path(directory));
            if (!locations.contains(leaf))
                locations.insert(leaf, QDir(target.path).filePath(directory));
        }
    }

    void protect(entry &item) const {
        if (locations.isEmpty() || !item.relative.contains('/') || !photo_albums::media_file(item.relative))
            return;
        qsizetype start = 0;
        for (auto end = item.relative.indexOf('/'); end >= 0; end = item.relative.indexOf('/', start)) {
            const auto part = item.relative.mid(start, end - start);
            start = end + 1;
            const auto album = locations.constFind(part);
            if (album == locations.cend() || existing.contains(normalized_path(item.relative.left(end))))
                continue;
            item.reason =
                QCoreApplication::translate(
                    "Fora.Deck", "This year already has an album at %1. Use Find albums and dates to compare it first.")
                    .arg(QDir::toNativeSeparators(*album));
            if (item.state == status::missing)
                item.state = status::conflict;
            else
                item.destination.clear();
            return;
        }
    }

    // Two proposed branches can collide before either exists in the chosen album.
    // Keep every branch available for explicit selection, without choosing one by scan order.
    void review_new_folders(QVector<entry> &entries) const {
        struct proposals {
            QString first;
            bool multiple = false;
            QVector<int> rows;
        };
        QMap<QString, proposals> pending;
        for (int row = 0; row < entries.size(); ++row) {
            const auto &item = entries.at(row);
            if (item.state != status::missing || !photo_albums::media_file(item.relative))
                continue;
            qsizetype start = 0;
            for (auto end = item.relative.indexOf('/'); end >= 0; end = item.relative.indexOf('/', start)) {
                const auto part = item.relative.mid(start, end - start);
                start = end + 1;
                if (!year(part) || locations.contains(part))
                    continue;
                auto &group = pending[part];
                const auto branch = normalized_path(item.relative.left(end));
                if (group.rows.isEmpty())
                    group.first = branch;
                else if (group.first != branch)
                    group.multiple = true;
                group.rows.append(row);
            }
        }
        for (auto group = pending.cbegin(); group != pending.cend(); ++group) {
            if (!group->multiple)
                continue;
            const auto reason =
                QCoreApplication::translate(
                    "Fora.Deck", "Several new folders use the year %1. Review the paths and select the files yourself.")
                    .arg(group.key());
            for (int row : group->rows) {
                auto &item = entries[row];
                item.review_album = true;
                item.reason = reason;
            }
        }
    }
};

QImage thumbnail(const entry &item) {
    if (item.original.size <= 0 || item.original.size > 64 * 1024 * 1024 ||
        !ContentWorker::supports_image(QFileInfo(item.path).suffix().toLower()))
        return {};
    const auto decoded = preview(item, false, 192);
    if (decoded.isNull())
        return {};
    return decoded.scaled(8, 8, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
        .convertToFormat(QImage::Format_RGBA8888_Premultiplied);
}

int brightness(const QImage &image) {
    int total = 0;
    for (int i = 0; i < 256; i += 4)
        total += image.constBits()[i] + image.constBits()[i + 1] + image.constBits()[i + 2];
    return total / (64 * 3);
}

// A small colour grid finds many resized or recompressed images without a model. It only creates review candidates.
class Pictures {
    struct sample {
        const entry *file;
        QImage cells;
    };
    std::array<QVector<sample>, 16> bins;
    const QVector<entry> &files;
    storage::thumbnail_reader read;
    bool indexed = false;

public:
    Pictures(const QVector<entry> &archive, storage::thumbnail_reader reader) : files(archive), read(reader) {}

    const entry *closest(const entry &item, const control &job, report &result) {
        const auto image = read(item);
        if (image.isNull())
            return nullptr;
        if (!indexed) {
            for (const auto &file : files) {
                if (job.stopped())
                    return nullptr;
                auto cells = read(file);
                if (!cells.isNull())
                    bins[brightness(cells) / 16].append({&file, std::move(cells)});
            }
            indexed = true;
        }
        const int center = brightness(image) / 16;
        int best = 64 * 3 * 10;
        const entry *match = nullptr;
        for (int i = qMax(0, center - 1); i <= qMin(15, center + 1); ++i) {
            for (const auto &candidate : std::as_const(bins[i])) {
                if (job.stopped())
                    return nullptr;
                if (result.picture_comparisons >= storage::max_picture_comparisons) {
                    result.pictures_limited = true;
                    return match;
                }
                ++result.picture_comparisons;
                int distance = 0;
                const auto *pixels = candidate.cells.constBits();
                for (int j = 0; j < 256 && distance < best; ++j)
                    distance += std::abs(int(image.constBits()[j]) - pixels[j]);
                if (distance < best) {
                    best = distance;
                    match = candidate.file;
                }
            }
        }
        return match;
    }
};

void set_match(entry &item, const entry &other, status state) {
    item.peer = other.path;
    item.other = other.original;
    item.state = state;
}

void check_exact(entry &item, const QVector<const entry *> &candidates, const control &job) {
    for (const auto *other : candidates) {
        if (job.stopped())
            return;
        if (other->original.identity == item.original.identity) {
            set_match(item, *other, status::hard_link);
            continue;
        }
        if (storage::identical(item.path, item.original, other->path, other->original, job)) {
            set_match(item, *other, status::exact);
            return;
        }
        // Digest equality alone must not confirm a copy after a read failure or a concurrent change.
        item.state = status::unchecked;
        item.reason = QCoreApplication::translate("Fora.Deck", "Could not verify both files. Check again.");
    }
}

void unavailable(report &result) {
    result.drives = placement::unknown;
    result.error = QCoreApplication::translate("Fora.Deck", "Reconnect the selected drive or choose the folder again.");
    for (auto &item : result.entries) {
        item.state = status::unchecked;
        item.reason = result.error;
    }
}

void mark_unreadable(report &result, entry &item) {
    warn(result, item.path);
    item.state = status::unchecked;
    item.reason = QCoreApplication::translate("Fora.Deck", "The file changed or could not be read.");
}

void progress(const control &job, const entry &item) {
    if (job.progress)
        job.progress(item.path, 0);
}
}

bool storage::validate(report &result) {
    const auto validate_folder = [](folder &expected) {
        if (!expected.valid())
            return false;
        const auto current = inspect_folder(expected.path);
        if (!same_location(expected, current))
            return false;
        // A successful check pins this operation to the observed, fully identified folder.
        if (expected.legacy_check_ms && current.created_ns)
            expected = current;
        return true;
    };
    if (!validate_folder(result.source) || (needs_target(result.operation) && !validate_folder(result.target))) {
        unavailable(result);
        return false;
    }
    if (needs_target(result.operation) && !storage::separate(result.source, result.target)) {
        result.error =
            QCoreApplication::translate("Fora.Deck", "Choose two separate folders. One cannot contain the other.");
        return false;
    }
    return true;
}

QStringList important_folders(const QSettings &settings) {
    return paths(settings.value("archive/important").toStringList());
}

QString reference_folder(const QSettings &settings) {
    return settings.value("archive/folder").toString();
}

folder reference_location(const QSettings &settings) {
    return storage::read_reference(settings, nullptr);
}

folder storage::read_reference(const QSettings &settings, const QStringList *folders) {
    folder result{reference_folder(settings), settings.value("archive/volume").toString(),
                  settings.value("archive/identity").toByteArray(), settings.value("archive/createdNs").toLongLong()};
    if (result.valid() && !settings.contains("archive/createdNs")) {
        result.legacy_check_ms = settings.value("archive/checkedBefore").toLongLong();
        if (!result.legacy_check_ms)
            result.legacy_check_ms = first_reference_check(settings, folders ? *folders : important_folders(settings));
    }
    return result;
}

QStringList cleanup_exclusions(const QSettings &settings) {
    return paths(important_folders(settings) + QStringList{reference_folder(settings)} +
                 settings.value("archive/excluded").toStringList());
}

void save_folders(QSettings &settings, const QStringList &important, const folder &reference,
                  const QStringList &exclusions) {
    if (settings.property("profile_locked").toBool())
        return;
    const auto selected = paths(important);
    const auto excluded = paths(exclusions);
    // Keep the original binding when an existing protection is saved again, even if a
    // different folder now occupies its path. Only removing the entry forgets that binding.
    const auto previous_locations = settings.value("archive/cleanupLocations").toMap();
    QVariantMap locations;
    for (const auto &path : paths(selected + excluded)) {
        const auto key = normalized_path(path);
        if (previous_locations.contains(key)) {
            locations.insert(key, previous_locations.value(key));
            continue;
        }
        const auto folder = inspect_folder(path);
        if (!folder.valid())
            continue;
        const auto info = storage::inspect_space(path, true);
        if (info.revision.identity == folder.identity)
            locations.insert(
                key, QVariantMap{{"volume", folder.volume}, {"identity", folder.identity}, {"created", info.created}});
    }
    if (!storage::same_location(reference_location(settings), reference)) {
        settings.remove("archive/checks");
        settings.remove("archive/reconnectRelative");
    } else
        for (const auto &previous : important_folders(settings))
            if (!selected.contains(previous, path_case_sensitivity))
                storage::forget_check(settings, previous);
    settings.setValue("archive/important", selected);
    settings.setValue("archive/folder", reference.path);
    settings.setValue("archive/volume", reference.volume);
    settings.setValue("archive/identity", reference.identity);
    if (reference.legacy_check_ms) {
        settings.remove("archive/createdNs");
        settings.setValue("archive/checkedBefore", reference.legacy_check_ms);
    } else {
        settings.remove("archive/checkedBefore");
        settings.setValue("archive/createdNs", reference.created_ns);
    }
    settings.setValue("archive/excluded", excluded);
    settings.setValue("archive/cleanupLocations", locations);
}

QImage preview(const entry &item, bool other, int maximum_side) {
    const auto &path = other ? item.peer : item.path;
    const auto &expected = other ? item.other : item.original;
    QFile file(path);
    if (maximum_side < 1 || !storage::open_current(file, expected))
        return {};
    const auto decoded = ContentWorker::read_image(file, maximum_side);
    return storage::unchanged(file, path, expected) ? decoded : QImage{};
}

bool entry::can_copy() const {
    return !destination.isEmpty() && original.valid() &&
           (state == status::missing || state == status::edition || state == status::similar ||
            state == status::planned);
}

qsizetype report::count(status state) const {
    return std::count_if(entries.cbegin(), entries.cend(), [state](const auto &item) { return item.state == state; });
}

void storage::finish(report &result, const control &job) {
    if (!storage::validate(result))
        return;
    result.cancelled = job.stopped();
    if (!result.cancelled && !verify_manifest(result, job))
        return;
    if (!result.cancelled)
        inspect_layout(result, job);
    if (!result.cancelled) {
        for (auto &item : result.entries) {
            if (job.stopped()) {
                result.cancelled = true;
                break;
            }
            if (item.state != status::unchecked && item.state != status::failed && item.state != status::damaged &&
                item.state != status::incomplete &&
                (inspect_file(item.path) != item.original ||
                 (item.other.valid() && inspect_file(item.peer) != item.other)))
                mark_unreadable(result, item);
        }
    }
    if (!result.cancelled && storage::validate(result)) {
        if (needs_target(result.operation))
            result.drives = drive_placement(result.source.path, result.target.path);
        if (!storage::validate(result))
            return;
        result.checked = QDateTime::currentDateTimeUtc();
        update_history(result);
    }
}

void storage::match_pictures(report &result, const QVector<entry> &files, const control &job, thumbnail_reader read) {
    Pictures pictures(files, read);
    for (auto &item : result.entries) {
        if (job.stopped() || result.pictures_limited)
            break;
        if (item.state == status::missing)
            if (const auto *picture = pictures.closest(item, job, result))
                set_match(item, *picture, status::similar);
    }
}

report compare(const folder &source, const folder &target, bool similar_pictures, const control &job,
               const check_summary &history, bool selected_album) {
    report result;
    result.source = source;
    result.target = target;
    if (!storage::validate(result))
        return result;
    if (storage::same_location(history.target, result.target)) {
        result.history = history;
        result.history.target = result.target;
    }
    auto originals = storage::scan(source, job);
    auto library = storage::scan(target, job);
    result.partial = originals.partial || library.partial;
    result.warnings = originals.issues + library.issues;
    result.entries = std::move(originals.files);
    QSet<qint64> sizes;
    for (const auto &item : std::as_const(result.entries))
        if (item.original.valid())
            sizes.insert(item.original.size);
    QSet<qint64> comparable;
    QSet<qint64> uncertain;
    QHash<QByteArray, QVector<const entry *>> candidates;
    QHash<QString, const entry *> editions;
    for (auto &file : library.files) {
        if (job.stopped())
            break;
        if (!file.original.valid())
            continue;
        const auto stem = edition_key(file.path);
        if (!stem.isEmpty() && !editions.contains(stem))
            editions.insert(stem, &file);
        if (!sizes.contains(file.original.size))
            continue;
        progress(job, file);
        comparable.insert(file.original.size);
        file.digest = storage::digest(file.path, file.original, job);
        if (file.digest.isEmpty()) {
            warn(result, file.path);
            uncertain.insert(file.original.size);
            continue;
        }
        candidates[file.digest].append(&file);
    }
    for (auto &item : result.entries) {
        if (job.stopped())
            break;
        if (!item.original.valid())
            continue;
        progress(job, item);
        item.destination = QDir(target.path).filePath(item.relative);
        item.state = status::missing;
        if (comparable.contains(item.original.size) || result.history.target.valid()) {
            item.digest = storage::digest(item.path, item.original, job);
            if (item.digest.isEmpty()) {
                mark_unreadable(result, item);
                continue;
            }
            check_exact(item, candidates.value(item.digest), job);
            if (item.state == status::unchecked)
                warn(result, item.path);
            else if (item.state == status::missing && uncertain.contains(item.original.size)) {
                item.state = status::unchecked;
                item.reason =
                    QCoreApplication::translate("Fora.Deck", "A candidate in the archive could not be checked.");
            }
        }
        if (item.state != status::missing)
            continue;
        if (!storage::free_path(target, item.relative)) {
            item.state = status::conflict;
            item.reason = QCoreApplication::translate(
                "Fora.Deck", "Destination already exists or is blocked. Nothing will be replaced.");
            continue;
        }
    }
    // Finish the exact comparisons independently of the optional visual search budget.
    if (similar_pictures && !job.stopped())
        storage::match_pictures(result, library.files, job, thumbnail);
    const ExistingYears years(target, library.directories);
    for (auto &item : result.entries) {
        if (job.stopped())
            break;
        if (item.state != status::missing && item.state != status::similar)
            continue;
        if (item.state == status::missing)
            if (const auto *edition = editions.value(edition_key(item.path)))
                set_match(item, *edition, status::edition);
        years.protect(item);
    }
    if (selected_album && !job.stopped())
        years.review_new_folders(result.entries);
    storage::finish(result, job);
    return result;
}

report duplicates(const folder &source, const control &job) {
    report result;
    result.operation = task::duplicates;
    result.source = source;
    if (!storage::validate(result))
        return result;
    auto files = storage::scan(source, job);
    result.partial = files.partial;
    result.warnings = files.issues;
    QHash<qint64, int> sizes;
    for (const auto &file : std::as_const(files.files))
        if (file.original.valid())
            ++sizes[file.original.size];
    QHash<QByteArray, const entry *> originals;
    QHash<QByteArray, const entry *> links;
    for (auto &file : files.files) {
        if (job.stopped())
            break;
        if (!file.original.valid()) {
            result.entries.append(file);
            continue;
        }
        if (sizes.value(file.original.size) == 1)
            continue;
        progress(job, file);
        if (const auto *linked = links.value(file.original.identity)) {
            set_match(file, *linked, status::hard_link);
        } else {
            links.insert(file.original.identity, &file);
            file.digest = storage::digest(file.path, file.original, job);
            if (file.digest.isEmpty()) {
                mark_unreadable(result, file);
            } else if (const auto *prior = originals.value(file.digest)) {
                check_exact(file, {prior}, job);
                if (file.state == status::unchecked)
                    warn(result, file.path);
            } else {
                originals.insert(file.digest, &file);
                continue;
            }
        }
        result.entries.append(file);
    }
    storage::finish(result, job);
    return result;
}

report copy_selected(report plan, const QSet<int> &rows, const control &job) {
    if (!plan.ready() || !needs_target(plan.operation) || (rows.isEmpty() && !plan.folders_only()) ||
        (plan.transferred && plan.operation != task::compare) || std::any_of(rows.begin(), rows.end(), [&](int row) {
            return row < 0 || row >= plan.entries.size() || !plan.entries.at(row).can_copy();
        })) {
        plan.error = QCoreApplication::translate("Fora.Deck", "Select missing files from a completed check.");
        return plan;
    }
    plan.checked = {};
    if (!storage::validate(plan) || (plan.operation != task::compare && !storage::prepare_transfer(plan, rows, job)))
        return plan;
    plan.transferred = true;
    for (int i = 0; i < plan.entries.size() && !job.stopped(); ++i) {
        auto &item = plan.entries[i];
        if (!rows.contains(i)) {
            if (item.state == status::planned && plan.operation == task::resume) {
                // Skipping a file cannot remove it from an existing backup description.
                item.state = status::incomplete;
                item.path = std::exchange(item.destination, {});
                item.original = {{}, {}, item.original.size};
                plan.partial = true;
            } else if (item.state == status::planned)
                item.state = status::excluded;
            continue;
        }
        progress(job, item);
        const auto relative =
            plan.operation == task::backup || plan.operation == task::resume ? "Files/" + item.relative : item.relative;
        if (storage::copy_file(plan.source, plan.target, item, relative, job)) {
            item.state = status::copied;
            item.reason.clear();
            item.review_album = false;
        } else {
            item.state = status::failed;
            plan.partial = true;
            if (!available(plan.source) || !available(plan.target))
                break;
        }
    }
    storage::finish(plan, job);
    return plan;
}
}
