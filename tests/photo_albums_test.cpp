#include <algorithm>
#include <QBuffer>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QStorageInfo>
#include <QTemporaryDir>
#include <QTest>
#include <stdexcept>

#include "ContentIndex.h"
#include "FileManager.h"
#include "PathHelpers.h"
#include "PhotoAlbums.h"
#include "SqliteHelpers.h"

namespace {
using namespace photo_albums;

bool write(const QString &path, const QByteArray &data) {
    QFile file(path);
    return QDir().mkpath(QFileInfo(path).absolutePath()) && file.open(QIODevice::WriteOnly) &&
           file.write(data) == data.size() && file.flush();
}

QByteArray exif_image(QDataStream::ByteOrder order, const QByteArray &original, const QByteArray &digitized) {
    QByteArray data;
    QDataStream out(&data, QIODevice::WriteOnly);
    out.setByteOrder(order);
    out.writeRawData(order == QDataStream::LittleEndian ? "II" : "MM", 2);
    out << quint16(42) << quint32(8);
    out << quint16(1) << quint16(0x8769) << quint16(4) << quint32(1) << quint32(26) << quint32(0);
    out << quint16(2);
    out << quint16(0x9003) << quint16(2) << quint32(20) << quint32(56);
    out << quint16(0x9004) << quint16(2) << quint32(20) << quint32(76);
    out << quint32(0);
    data += original + '\0' + digitized + '\0';
    QByteArray marker("\xff\xe1", 2);
    marker += char(0);
    marker += char(data.size() + 8);
    marker.append("Exif\0\0", 6);
    marker += data;
    QImage photo(48, 36, QImage::Format_RGB32);
    photo.fill(Qt::cyan);
    QBuffer jpeg;
    if (!jpeg.open(QIODevice::WriteOnly) || !photo.save(&jpeg, "JPEG"))
        return {};
    auto encoded = jpeg.data();
    encoded.insert(2, marker);
    return encoded;
}

struct folders {
    QTemporaryDir root{QDir::current().filePath("album-test-XXXXXX")};
    const QString source = root.filePath("Originals");
    const QString target = root.filePath("Archive");

    folders() {
        if (!root.isValid() || !QDir().mkpath(source) || !QDir().mkpath(target))
            throw std::runtime_error("Cannot create the temporary album folders");
    }

    archive::report check() const {
        return archive::compare(archive::inspect_folder(source), archive::inspect_folder(target), false);
    }
};

bool clue_for(const photo &item, origin which, int year) {
    return std::any_of(item.clues.cbegin(), item.clues.cend(),
                       [=](const auto &clue) { return clue.source == which && clue.year == year; });
}

using connection = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;
connection create(const QString &path) {
    sqlite3 *raw = nullptr;
    if (sqlite3_open(path.toUtf8().constData(), &raw) != SQLITE_OK)
        throw std::runtime_error("Cannot create test cache");
    return {raw, sqlite3_close};
}

// Supply a previously recognized local sample. No OCR model, downloads or operating-system languages are required.
content_scope recognized_image(const folders &tree, const QString &path, const QString &text) {
    using namespace foradeck;
    const auto root = normalized_path(tree.source);
    const auto volume = FileManager::content_volume(path);
    content_scope area{tree.root.filePath("catalog.sqlite"), "approved", {root}, {}, {{root, volume}}};
    area.features.ocr = true;
    const QFileInfo metadata(path);
    {
        auto db = create(area.database);
        sqlite_execute(db.get(),
                       "CREATE TABLE files(path TEXT PRIMARY KEY, scope TEXT, volume_root TEXT, volume_device TEXT)");
        SqliteStatement file(db.get(), "INSERT INTO files VALUES(?,?,?,?)");
        file.bind(1, path);
        file.bind(2, area.key);
        file.bind(3, normalized_path(QStorageInfo(path).rootPath()));
        file.bind(4, volume);
        file.next();
    }
    {
        auto db = create(tree.root.filePath("content-index.sqlite"));
        sqlite_execute(db.get(), "PRAGMA user_version=2;"
                                 "CREATE TABLE items(id INTEGER PRIMARY KEY,path TEXT UNIQUE,device TEXT,bytes "
                                 "INTEGER,modified INTEGER,created INTEGER,revision INTEGER);"
                                 "CREATE VIRTUAL TABLE documents USING fts5(body);"
                                 "CREATE TABLE recognition(item INTEGER PRIMARY KEY,engine TEXT);"
                                 "INSERT INTO recognition VALUES(1,'ocr:fixture');");
        SqliteStatement item(db.get(), "INSERT INTO items VALUES(1,?,?,?,?,?,?)");
        item.bind(1, path);
        item.bind(2, volume);
        item.bind(3, metadata.size());
        item.bind(4, metadata.lastModified().toMSecsSinceEpoch());
        item.bind(5, metadata.birthTime().toMSecsSinceEpoch());
        item.bind(6, FileManager::file_revision(path));
        item.next();
        SqliteStatement document(db.get(), "INSERT INTO documents(rowid,body) VALUES(1,?)");
        document.bind(1, text);
        document.next();
    }
    return area;
}
}

class PhotoAlbumsTest final : public QObject {
    Q_OBJECT
private slots:
    void original_and_digitized_dates_data() {
        QTest::addColumn<bool>("little");
        QTest::newRow("intel") << true;
        QTest::newRow("motorola") << false;
    }

    void original_and_digitized_dates() {
        QFETCH(bool, little);
        folders tree;
        const auto bytes = exif_image(little ? QDataStream::LittleEndian : QDataStream::BigEndian,
                                      "1998:07:15 10:34:11", "2020:06:01 11:00:00");
        QVERIFY(!bytes.isEmpty());
        QVERIFY(!QImage::fromData(bytes).isNull());
        const auto path = tree.source + "/2000/Seaside_2001.jpg";
        QVERIFY(write(path, bytes));
        const auto report = tree.check();
        QVERIFY(report.ready());
        const auto result = inspect(report, nullptr);
        QCOMPARE(result.photos.size(), 1);
        const auto &picture = result.photos.first();
        QVERIFY(clue_for(picture, origin::camera, 1998));
        QVERIFY(clue_for(picture, origin::digitized, 2020));
        QVERIFY(clue_for(picture, origin::file_name, 2001));
        QVERIFY(clue_for(picture, origin::folder, 2000));
        QVERIFY(clue_for(picture, origin::modified, QFileInfo(path).lastModified().date().year()));
        QVERIFY(picture.conflicting);
        QVERIFY(!picture.possible_scan);
        QCOMPARE(result.suggested_year, 1998);
        QFile original(path);
        QVERIFY(original.open(QIODevice::ReadOnly));
        QCOMPARE(original.readAll(), bytes);
    }

    void scan_stamp_requires_current_authorized_ocr() {
        folders tree;
        const auto path = tree.source + "/Скан_0184.jpg";
        const auto bytes = exif_image(QDataStream::LittleEndian, "2023:09:25 14:26:03", "2023:09:25 14:26:03");
        QVERIFY(!bytes.isEmpty());
        QVERIFY(write(path, bytes));
        QVERIFY(QDir().mkpath(tree.target + "/Семья/1998"));
        QVERIFY(QDir().mkpath(tree.target + "/Семья/2023"));
        auto area = recognized_image(tree, path, "У моря · 15.07.1998");
        QVERIFY(area.allows(path));
        const auto report = tree.check();
        const auto only_file = inspect(report, nullptr);
        QCOMPARE(only_file.photos.size(), 1);
        QVERIFY(only_file.photos.first().possible_scan);
        QVERIFY(clue_for(only_file.photos.first(), origin::digitized, 2023));
        QCOMPARE(only_file.suggested_year, 0);
        const auto result = inspect(report, &area);
        QCOMPARE(result.recognized, 1);
        QVERIFY(clue_for(result.photos.first(), origin::stamp, 1998));
        QVERIFY(result.photos.first().conflicting);
        QCOMPARE(result.suggested_year, 1998);
        const auto first = ranked(result, 1998);
        QCOMPARE(first.size(), 1);
        QCOMPARE(first.first().destination.path, tree.target + "/Семья/1998");
        const auto corrected = ranked(result, 2023);
        QCOMPARE(corrected.size(), 1);
        QCOMPARE(corrected.first().destination.path, tree.target + "/Семья/2023");
        area.features.ocr = false;
        QCOMPARE(inspect(report, &area).recognized, 0);
        area.features.ocr = true;
        area.exclusions = {normalized_path(tree.source)};
        QCOMPARE(inspect(report, &area).recognized, 0);
        area.exclusions.clear();
        QVERIFY(content_index::image_stamp_text(area, {path}, [] { return true; }).isEmpty());
        const auto before = QFileInfo(path).lastModified();
        auto changed = bytes;
        changed[changed.size() - 3] ^= 1;
        QVERIFY(write(path, changed));
        QFile updated(path);
        QVERIFY(updated.open(QIODevice::ReadWrite));
        QVERIFY(updated.setFileTime(before, QFileDevice::FileModificationTime));
        updated.close();
        QVERIFY(content_index::image_stamp_text(area, {path}, {}).isEmpty());
        const auto stale = inspect(report, &area);
        QVERIFY(stale.photos.isEmpty());
        QVERIFY(stale.limited);
    }

    void album_overlap_events_and_existing_year_subfolder() {
        folders tree;
        const auto bytes = exif_image(QDataStream::LittleEndian, "1998:07:15 10:34:11", "2005:11:01 13:15:00");
        QVERIFY(!bytes.isEmpty());
        const auto album = tree.target + "/Family/1998";
        const auto originals = tree.source + "/1998";
        QVERIFY(write(originals + "/Лето у моря.jpg", bytes));
        QVERIFY(write(originals + "/video.mp4", "home video"));
        QVERIFY(write(album + "/old-name.jpg", bytes));
        QVERIFY(write(tree.target + "/Лето у моря/another.jpg", "unknown"));
        QVERIFY(write(tree.target + "/Other/video.mp4", "different video"));
        QVERIFY(write(tree.target + "/Summer/2002/old.jpg", "other"));
        const auto report = tree.check();
        QCOMPARE(report.count(archive::status::exact), 1);
        QCOMPARE(report.count(archive::status::edition), 1);
        QVERIFY(std::any_of(report.entries.cbegin(), report.entries.cend(),
                            [&](const auto &item) { return item.reason.contains(QDir::toNativeSeparators(album)); }));
        QVERIFY(std::none_of(report.entries.cbegin(), report.entries.cend(),
                             [](const auto &item) { return item.can_copy(); }));
        QVERIFY(!QFileInfo::exists(tree.target + "/1998"));
        const auto result = inspect(report, nullptr);
        QCOMPARE(result.photos.size(), 2);
        QCOMPARE(result.suggested_year, 1998);
        const auto alternatives = ranked(result, 1998);
        QCOMPARE(alternatives.size(), 3);
        const auto &best = alternatives.first();
        QCOMPARE(best.destination.path, album);
        QCOMPARE(best.source.path, originals);
        QCOMPARE(best.shared_files, 1);
        QVERIFY(best.examples.contains("old-name.jpg"));
        QVERIFY(alternatives.at(1).events.contains("моря"));
        QCOMPARE(alternatives.at(2).matching_names, 1);
        QCOMPARE(alternatives.at(2).shared_files, 0);
        QVERIFY(!QFileInfo::exists(album + "/video.mp4"));
        const auto selected = archive::compare(best.source, best.destination, false);
        QCOMPARE(selected.count(archive::status::missing), 1);
        QSet<int> rows;
        for (int i = 0; i < selected.entries.size(); ++i)
            if (selected.entries.at(i).state == archive::status::missing)
                rows.insert(i);
        QCOMPARE(archive::copy_selected(selected, rows).count(archive::status::copied), 1);
        QVERIFY(archive::same_content(originals + "/video.mp4", album + "/video.mp4"));
        QVERIFY(!QFileInfo::exists(album + "/1998"));
    }

    void album_evidence_is_scoped_to_the_selected_branch() {
        folders tree;
        QVERIFY(write(tree.source + "/1998/own.jpg", "original"));
        QVERIFY(write(tree.source + "/2002/winter.jpg", "sibling"));
        QVERIFY(write(tree.target + "/Winter/1998/winter.jpg", "sibling"));
        QVERIFY(write(tree.target + "/Vacation/1998/renamed.jpg", "original"));
        const auto result = inspect(tree.check(), nullptr);
        const auto alternatives = ranked(result, 1998);
        QVERIFY(alternatives.size() >= 2);
        QCOMPARE(alternatives.first().destination.path, tree.target + "/Vacation/1998");
        QCOMPARE(alternatives.first().shared_files, 1);
        const auto sibling = std::ranges::find_if(
            alternatives, [&](const album &item) { return item.destination.path == tree.target + "/Winter/1998"; });
        QVERIFY(sibling != alternatives.cend());
        QCOMPARE(sibling->source.path, tree.source + "/1998");
        QCOMPARE(sibling->shared_files, 0);
        QCOMPARE(sibling->matching_names, 0);
        QVERIFY(!sibling->events.contains("winter"));
    }

    void tied_years_offer_both_existing_albums() {
        folders tree;
        QVERIFY(write(tree.source + "/Trip_1998.png", "one"));
        QVERIFY(write(tree.source + "/Summer_2002.jpeg", "two"));
        QVERIFY(QDir().mkpath(tree.target + "/Family/1998"));
        QVERIFY(QDir().mkpath(tree.target + "/Family/2002"));
        QVERIFY(QDir().mkpath(tree.target + "/Family/2020"));
        const auto report = tree.check();
        const auto result = inspect(report, nullptr);
        QCOMPARE(result.suggested_year, 0);
        const auto alternatives = ranked(result, 0);
        QCOMPARE(alternatives.size(), 2);
        QCOMPARE(alternatives.at(0).destination.path, tree.target + "/Family/1998");
        QCOMPARE(alternatives.at(1).destination.path, tree.target + "/Family/2002");
    }

    void existing_year_allows_adding_files_inside_the_same_folder() {
        folders tree;
        QVERIFY(write(tree.source + "/2001/one.png", "new photo"));
        QVERIFY(write(tree.source + "/2001/notes.txt", "notes"));
        QVERIFY(QDir().mkpath(tree.target + "/Family/2001"));
        auto report = tree.check();
        QCOMPARE(report.count(archive::status::conflict), 1);
        QCOMPARE(report.count(archive::status::missing), 1);
        QVERIFY(QDir().mkpath(tree.target + "/2001"));
        report = tree.check();
        QCOMPARE(report.count(archive::status::missing), 2);
        const auto year = archive::inspect_folder(tree.target + "/2001");
        const auto nested = archive::compare(report.source, year, false);
        QCOMPARE(nested.count(archive::status::conflict), 1);
        QCOMPARE(nested.count(archive::status::missing), 1);
        QVERIFY(!QFileInfo::exists(tree.target + "/2001/2001"));
    }

    void nested_year_must_not_create_another_album_under_a_different_branch() {
        folders tree;
        const auto album = tree.target + "/Family/1998";
        const auto branch = tree.source + "/Incoming/Slides/1998";
        QVERIFY(write(branch + "/Beach/new.jpg", "new photo"));
        QVERIFY(write(branch + "/Beach/clip.mp4", "new video"));
        QVERIFY(write(tree.source + "/Family/1998/other.jpg", "photo in the right folder"));
        QVERIFY(write(album + "/old.jpg", "archived photo"));
        const auto report = tree.check();
        QVERIFY(report.ready());
        QCOMPARE(report.count(archive::status::conflict), 2);
        QCOMPARE(report.count(archive::status::missing), 1);
        for (const auto &item : report.entries) {
            if (item.relative.startsWith("Incoming/")) {
                QVERIFY(!item.can_copy());
                QVERIFY(item.reason.contains(QDir::toNativeSeparators(album)));
            } else
                QVERIFY(item.can_copy());
        }
        const auto nested = archive::compare(archive::inspect_folder(branch), archive::inspect_folder(album), false);
        QVERIFY(nested.ready());
        QCOMPARE(nested.count(archive::status::missing), 2);
        QVERIFY(!QFileInfo::exists(tree.target + "/Incoming/Slides/1998"));
    }

    void malformed_dates_and_stale_or_cancelled_comparison() {
        folders tree;
        QVERIFY(write(tree.source + "/IMG_1998.jpg", QByteArray::fromHex("ffd8ffe1ffff457869660000")));
        QVERIFY(write(tree.source + "/IMG_19990230.jpg", QByteArray::fromHex("49492a00ffffffff")));
        QVERIFY(write(tree.source + "/IMG_1234.jpg", QByteArray::fromHex("4d4d002a00000008ffff")));
        const auto report = tree.check();
        const auto result = inspect(report, nullptr);
        QCOMPARE(result.photos.size(), 3);
        QCOMPARE(result.suggested_year, 0);
        QVERIFY(result.albums.isEmpty());
        const auto cancelled = inspect(report, nullptr, {[] { return true; }, {}});
        QVERIFY(cancelled.photos.isEmpty());
        QVERIFY(QDir().rename(tree.target, tree.target + "-away"));
        QVERIFY(!inspect(report, nullptr).error.isEmpty());
        QVERIFY(!inspect(archive::duplicates(archive::inspect_folder(tree.source)), nullptr).error.isEmpty());
    }
};

QTEST_GUILESS_MAIN(PhotoAlbumsTest)
#include "photo_albums_test.moc"
