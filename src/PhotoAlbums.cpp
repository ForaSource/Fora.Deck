#include <algorithm>
#include <optional>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QMap>
#include <QRegularExpression>
#include <QtEndian>

#include "ArchiveStorage.h"
#include "ContentIndex.h"
#include "ContentVideo.h"
#include "ContentWorker.h"
#include "FileManager.h"
#include "PathHelpers.h"
#include "PhotoAlbums.h"

namespace photo_albums {
namespace {
constexpr int media_limit = 2000;
constexpr int album_limit = 500;
constexpr int header_limit = 256 * 1024;

bool possible_year(int year) {
    return year >= 1800 && year <= QDate::currentDate().year();
}

// Locate TIFF payloads in bounded headers. Never follow offsets into the compressed pixel data.
QByteArrayView exif(QByteArrayView bytes) {
    if (bytes.startsWith("II") || bytes.startsWith("MM"))
        return bytes;
    const auto *raw = bytes.data();
    const auto size = bytes.size();
    if (size >= 4 && bytes.startsWith("\xff\xd8")) {
        qsizetype i = 2;
        while (i + 4 <= size && quint8(raw[i]) == 0xff) {
            while (i < size && quint8(raw[i]) == 0xff)
                ++i;
            if (i + 3 > size || quint8(raw[i]) == 0xda || quint8(raw[i]) == 0xd9)
                break;
            const auto marker = quint8(raw[i++]);
            const auto length = qFromBigEndian<quint16>(raw + i);
            if (length < 2 || length > size - i)
                break;
            if (marker == 0xe1 && length >= 8 && bytes.sliced(i + 2, 6) == QByteArrayView("Exif\0\0", 6))
                return bytes.sliced(i + 8, length - 8);
            i += length;
        }
    } else if (bytes.startsWith("\x89PNG\r\n\x1a\n")) {
        qsizetype i = 8;
        while (i + 12 <= size) {
            const auto length = qFromBigEndian<quint32>(raw + i);
            if (length > quint32(size - i - 12) || bytes.sliced(i + 4, 4) == "IDAT")
                break;
            if (bytes.sliced(i + 4, 4) == "eXIf")
                return bytes.sliced(i + 8, length);
            i += 12 + length;
        }
    } else if (size >= 12 && bytes.startsWith("RIFF") && bytes.sliced(8, 4) == "WEBP") {
        qsizetype i = 12;
        while (i + 8 <= size) {
            const auto length = qFromLittleEndian<quint32>(raw + i + 4);
            if (length > quint32(size - i - 8))
                break;
            if (bytes.sliced(i, 4) == "EXIF") {
                const auto data = bytes.sliced(i + 8, length);
                return data.startsWith(QByteArrayView("Exif\0\0", 6)) ? data.sliced(6) : data;
            }
            i += 8 + length + (length % 2);
        }
    }
    return {};
}

void exif_dates(photo &result, QByteArrayView data) {
    if (data.size() < 8 || (!data.startsWith("II") && !data.startsWith("MM")))
        return;
    const auto *raw = data.data();
    const bool little = raw[0] == 'I';
    const auto word = [&](qsizetype i) {
        return little ? qFromLittleEndian<quint16>(raw + i) : qFromBigEndian<quint16>(raw + i);
    };
    const auto number = [&](qsizetype i) {
        return little ? qFromLittleEndian<quint32>(raw + i) : qFromBigEndian<quint32>(raw + i);
    };
    if (word(2) != 42)
        return;
    const auto size = quint32(data.size());
    const auto read_ifd = [&](quint32 start) {
        quint32 exif_offset = 0;
        if (start < 8 || start > size - 2)
            return exif_offset;
        const auto count = word(start);
        if (count > 512 || count > (size - start - 2) / 12)
            return exif_offset;
        for (int i = 0; i < count; ++i) {
            const auto item = start + 2 + i * 12;
            const auto tag = word(item);
            const auto type = word(item + 2);
            const auto length = number(item + 4);
            const auto offset = number(item + 8);
            if (tag == 0x8769 && type == 4 && length == 1) {
                exif_offset = offset;
                continue;
            }
            if (type != 2 || (length != 19 && length != 20) || offset > size || length > size - offset)
                continue;
            if (tag != 0x9003 && tag != 0x9004 && tag != 0x0132)
                continue;
            const auto text = QString::fromLatin1(raw + offset, 19);
            const auto date = QDate::fromString(text.left(10), "yyyy:MM:dd");
            if (!date.isValid() || text[10] != ' ' || !QTime::fromString(text.mid(11), "HH:mm:ss").isValid() ||
                !possible_year(date.year()))
                continue;
            const origin source = tag == 0x9003 ? origin::camera : tag == 0x9004 ? origin::digitized : origin::metadata;
            if (std::none_of(result.clues.cbegin(), result.clues.cend(),
                             [source](const clue &item) { return item.source == source; }))
                result.clues.append({source, date.year(), text});
        }
        return exif_offset;
    };
    const auto primary = number(4);
    const auto nested = read_ifd(primary);
    if (nested && nested != primary)
        read_ifd(nested);
}

QSet<int> years_in(const QString &text) {
    static const QRegularExpression date(
        R"((?<!\d)(?:(18\d\d|19\d\d|20\d\d)(?:[-_./ ]?([01]\d)[-_./ ]?([0-3]\d))?|([0-3]\d)[-./ ]([01]\d)[-./ ](18\d\d|19\d\d|20\d\d))(?!\d))");
    QSet<int> result;
    auto matches = date.globalMatch(text);
    while (matches.hasNext() && result.size() < 8) {
        const auto match = matches.next();
        const int year = match.captured(match.capturedLength(1) > 0 ? 1 : 6).toInt();
        if (!possible_year(year))
            continue;
        if (match.capturedLength(2) > 0 && !QDate(year, match.captured(2).toInt(), match.captured(3).toInt()).isValid())
            continue;
        if (match.capturedLength(4) > 0 && !QDate(year, match.captured(5).toInt(), match.captured(4).toInt()).isValid())
            continue;
        result.insert(year);
    }
    return result;
}

void name_clues(photo &item, origin source, const QString &name) {
    static const QRegularExpression serial(R"(^(?:img|dsc|pic|pxl|_mg|dscn|vid)[_ -]?\d{4}$)",
                                           QRegularExpression::CaseInsensitiveOption);
    if (source == origin::file_name && serial.match(name).hasMatch())
        return;
    const auto years = years_in(name);
    for (int year : years) {
        const auto position = name.indexOf(QString::number(year));
        item.clues.append({source, year, name.mid(qMax<qsizetype>(0, position - 22), 55).simplified()});
    }
}

int confidence(origin source, bool scan) {
    switch (source) {
    case origin::camera:
        return scan ? 0 : 90;
    case origin::stamp:
        return scan ? 85 : 65;
    case origin::file_name:
        return scan ? 45 : 55;
    case origin::folder:
        return 50;
    default:
        return 0;
    }
}

std::optional<photo> inspect_photo(const archive::entry &file, const QString &source_name, const QString &stamp) {
    const QFileInfo info(file.path);
    photo result;
    result.relative = file.relative;
    const auto folders =
        result.relative.contains('/') ? source_name + '/' + result.relative.section('/', 0, -2) : source_name;
    static const QRegularExpression scan(
        R"((?:^|[^\p{L}])(?:scan(?:ner|ned|s)?|digitiz(?:ation|ed)|скан\p{L}*|оцифр\p{L}*)(?:$|[^\p{L}]))",
        QRegularExpression::CaseInsensitiveOption);
    result.possible_scan = scan.match(source_name + '/' + result.relative).hasMatch();
    const bool image = ContentWorker::supports_image(info.suffix().toLower());
    if (image) {
        QFile input(file.path);
        if (!archive::storage::open_current(input, file.original))
            return std::nullopt;
        const auto header = input.read(header_limit);
        if (input.error() != QFileDevice::NoError || !archive::storage::unchanged(input, file.path, file.original))
            return std::nullopt;
        exif_dates(result, exif(header));
        if (!stamp.isEmpty())
            name_clues(result, origin::stamp, stamp);
    }
    name_clues(result, origin::file_name, info.completeBaseName());
    name_clues(result, origin::folder, folders);
    const auto append_timestamp = [&](origin source, const QDateTime &date) {
        if (date.isValid())
            result.clues.append({source, date.date().year(), date.toString(Qt::ISODate)});
    };
    append_timestamp(origin::created, info.birthTime());
    append_timestamp(origin::modified, info.lastModified());
    if (archive::storage::inspect_file(file.path) != file.original)
        return std::nullopt;
    QSet<int> all;
    QMap<int, int> scores;
    for (const auto &value : std::as_const(result.clues)) {
        all.insert(value.year);
        const auto points = confidence(value.source, result.possible_scan);
        if (points > 0)
            scores[value.year] += points;
    }
    int best = 0;
    for (auto i = scores.cbegin(); i != scores.cend(); ++i)
        if (i.value() > best) {
            result.suggested_year = i.key();
            best = i.value();
        }
    result.conflicting = all.size() > 1;
    return result;
}

QString key(const QString &name) {
    return name.normalized(QString::NormalizationForm_C).toCaseFolded();
}

QSet<QString> event_words(const QString &name) {
    static const QRegularExpression token(R"(\p{L}{3,})");
    static const QSet<QString> ignored{"img",   "vid",     "pxl",        "dsc",    "png",     "jpg",       "jpeg",
                                       "mov",   "mp4",     "photos",     "photo",  "files",   "originals", "pictures",
                                       "album", "archive", "scan",       "scans",  "scanned", "camera",    "images",
                                       "video", "фото",    "фотографии", "снимки", "архив",   "альбом",    "оригиналы",
                                       "скан",  "сканы",   "видео",      "год"};
    QSet<QString> result;
    const auto text = key(name);
    auto matches = token.globalMatch(text);
    while (matches.hasNext() && result.size() < 24) {
        const auto word = matches.next().captured();
        if (!ignored.contains(word))
            result.insert(word);
    }
    return result;
}

QString parent_folder(const QString &relative) {
    return relative.contains('/') ? relative.section('/', 0, -2) : QString{};
}

struct branch_data {
    QSet<QString> file_names;
    QSet<QString> events;
    QHash<QString, int> overlap;
};

struct source_data {
    QHash<QString, branch_data> branches;
    QHash<QString, QSet<QString>> folders;
    QHash<int, QSet<QString>> by_year;
    QMap<int, int> votes;

    void add(const photo &item, const QString &peer_folder) {
        if (item.suggested_year)
            ++votes[item.suggested_year];
        const auto name = QFileInfo(item.relative);
        const auto file_name = key(name.fileName());
        const auto path = parent_folder(item.relative);
        const auto words = event_words(name.completeBaseName()) | event_words(path);
        // A photo contributes only to its own branch and its ancestors. An album
        // without a selected branch is still compared with the whole source.
        const auto record = [&](const QString &prefix) {
            auto &branch = branches[prefix];
            branch.file_names.insert(file_name);
            branch.events.unite(words);
            if (!peer_folder.isEmpty())
                ++branch.overlap[peer_folder];
        };
        QString prefix;
        record(prefix);
        const auto parts = path.split('/', Qt::SkipEmptyParts);
        for (const auto &part : parts) {
            if (!prefix.isEmpty())
                prefix += '/';
            prefix += part;
            record(prefix);
            folders[key(part)].insert(prefix);
            const auto years = years_in(part);
            for (int year : years)
                by_year[year].insert(prefix);
        }
    }
};

struct examples {
    QStringList names;
    QStringList matching;
};

void find_albums(assessment &result, const archive::report &comparison, const source_data &source,
                 const archive::control &job) {
    const auto inventory = archive::storage::scan(comparison.target, job);
    result.limited |= inventory.partial;
    QHash<QString, examples> contents;
    const auto all_names = source.branches.value(QString{}).file_names;
    for (const auto &file : inventory.files) {
        if (job.stopped())
            return;
        if (!file.original.valid() || !media_file(file.relative))
            continue;
        auto &folder = contents[parent_folder(file.relative)];
        const auto name = QFileInfo(file.relative).fileName();
        if (folder.names.size() < 2)
            folder.names.append(name);
        if (const auto match = all_names.constFind(key(name)); match != all_names.cend())
            folder.matching.append(*match);
    }
    const auto consider = [&](const QString &directory) {
        const auto path = QDir::cleanPath(QDir(comparison.target.path).filePath(directory));
        const auto leaf = QFileInfo(path).fileName();
        const auto label = directory.isEmpty() ? leaf : directory;
        album candidate;
        candidate.years = years_in(label);
        auto branches = source.folders.value(key(leaf));
        candidate.matching_folder =
            !branches.isEmpty() || key(leaf) == key(QFileInfo(comparison.source.path).fileName());
        if (branches.isEmpty())
            for (int year : candidate.years)
                branches.unite(source.by_year.value(year));
        // A selected 1998 subfolder belongs inside the existing 1998 album, never inside 1998/1998.
        if (branches.size() > 1) {
            result.limited = true;
            return;
        }
        const auto branch = branches.isEmpty() ? QString{} : *branches.cbegin();
        const auto evidence = source.branches.constFind(branch);
        if (evidence == source.branches.cend())
            return;
        candidate.events = (event_words(label) & evidence->events).values();
        candidate.events.sort();
        candidate.shared_files = evidence->overlap.value(normalized_path(path));
        const auto examples = contents.constFind(directory);
        if (examples != contents.cend()) {
            candidate.examples = examples->names;
            for (const auto &name : examples->matching)
                if (evidence->file_names.contains(name))
                    ++candidate.matching_names;
        }
        if (!candidate.matching_folder && !candidate.shared_files && !candidate.matching_names &&
            candidate.years.isEmpty() && candidate.events.isEmpty())
            return;
        if (result.albums.size() >= album_limit) {
            result.limited = true;
            return;
        }
        candidate.source = branch.isEmpty() ? comparison.source
                                            : archive::inspect_folder(QDir(comparison.source.path).filePath(branch));
        candidate.destination = archive::inspect_folder(path);
        if (candidate.source.volume != comparison.source.volume ||
            candidate.destination.volume != comparison.target.volume ||
            !archive::storage::separate(candidate.source, candidate.destination)) {
            result.limited = true;
            return;
        }
        result.albums.append(std::move(candidate));
    };
    consider({});
    for (const auto &directory : inventory.directories) {
        if (job.stopped())
            return;
        consider(directory);
    }
}
}

bool media_file(const QString &path) {
    const auto extension = QFileInfo(path).suffix().toLower();
    return ContentWorker::supports_image(extension) || content_video::supported(extension);
}

assessment inspect(const archive::report &comparison, const content_scope *ocr, const archive::control &job) {
    const auto unavailable = [] {
        assessment invalid;
        invalid.error = QCoreApplication::translate("Fora.Deck", "Folders changed or unavailable. Compare them again.");
        return invalid;
    };
    if (!comparison.ready() || comparison.operation != archive::task::compare ||
        !archive::available(comparison.source) || !archive::available(comparison.target))
        return unavailable();
    assessment result;
    result.limited = comparison.partial;
    QStringList paths;
    QVector<const archive::entry *> selected;
    for (const auto &item : comparison.entries) {
        if (job.stopped())
            return {};
        if (!item.original.valid() || item.state == archive::status::unchecked || !media_file(item.path))
            continue;
        if (selected.size() >= media_limit) {
            result.limited = true;
            break;
        }
        selected.append(&item);
        if (ocr)
            paths.append(item.path);
    }
    const auto stamps = ocr ? content_index::image_stamp_text(*ocr, paths, job.cancelled) : QHash<QString, QString>{};
    source_data source;
    const auto name = QFileInfo(comparison.source.path).fileName();
    source.branches[QString{}].events = event_words(name);
    for (const auto *item : std::as_const(selected)) {
        if (job.stopped())
            return {};
        if (job.progress)
            job.progress(item->path, 0);
        const auto found = inspect_photo(*item, name, stamps.value(item->path));
        if (!found) {
            result.limited = true;
            continue;
        }
        if (!stamps.value(item->path).isEmpty())
            ++result.recognized;
        QString peer_folder;
        if (item->state == archive::status::exact || item->state == archive::status::copied) {
            if (item->other.valid() && archive::storage::inspect_file(item->peer) == item->other)
                peer_folder = normalized_path(QFileInfo(item->peer).absolutePath());
            else
                result.limited = true;
        }
        source.add(*found, peer_folder);
        result.photos.append(*found);
    }
    int votes = 0;
    for (auto year = source.votes.cbegin(); year != source.votes.cend(); ++year) {
        if (year.value() > votes) {
            result.suggested_year = year.key();
            votes = year.value();
        } else if (year.value() == votes) {
            result.suggested_year = 0;
        }
    }
    if (!result.photos.isEmpty())
        find_albums(result, comparison, source, job);
    if (!archive::available(comparison.source) || !archive::available(comparison.target))
        return unavailable();
    return result;
}

QVector<album> ranked(const assessment &result, int confirmed_year) {
    QSet<int> observed;
    if (!confirmed_year)
        for (const auto &item : result.photos)
            for (const auto &value : item.clues)
                if (confidence(value.source, item.possible_scan) > 0)
                    observed.insert(value.year);
    const auto points = [&](const album &item) {
        const int matched_year = confirmed_year ? confirmed_year : result.suggested_year;
        const int date = item.years.contains(matched_year) ? 70 : (item.years.intersects(observed) ? 50 : 0);
        return qMin(item.shared_files, 10) * 100 + date + (item.matching_folder ? 30 : 0) +
               qMin(int(item.events.size()), 4) * 12 + qMin(item.matching_names, 5) * 5;
    };
    QVector<album> chosen;
    for (const auto &item : result.albums) {
        if (confirmed_year && !item.years.isEmpty() && !item.years.contains(confirmed_year))
            continue;
        if (points(item) > 0)
            chosen.append(item);
    }
    std::sort(chosen.begin(), chosen.end(), [&](const album &a, const album &b) {
        const auto first = points(a);
        const auto second = points(b);
        return first == second ? a.destination.path < b.destination.path : first > second;
    });
    return chosen;
}
}
