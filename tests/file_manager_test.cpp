#include <atomic>
#include <ctime>
#include <memory>
#include <optional>
#include <QDir>
#include <QFile>
#include <QFutureWatcher>
#include <QSaveFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QtTest>

#include "file_manager_fixture.h"
#include "FileManager.h"
#include "FileQuery.h"
#include "FileWatch.h"
#include "IndexStorage.h"
#include "PathHelpers.h"
#include "SqliteHelpers.h"

namespace {
bool write_file(const QString &path, const QByteArray &contents = "fixture") {
    QFile file(path);
    return QDir().mkpath(QFileInfo(path).absolutePath()) && file.open(QIODevice::WriteOnly) &&
           file.write(contents) == contents.size() && file.flush();
}

template <typename Result, typename Start> Result wait_for_result(Start start) {
    std::optional<Result> result;
    QObject receiver;
    start(&receiver, [&](Result value) { result.emplace(std::move(value)); });
    if (!QTest::qWaitFor([&] { return result.has_value(); }, 5000)) {
        QTest::qFail("FileManager did not deliver the result", __FILE__, __LINE__);
        return {};
    }
    return std::move(*result);
}

QVector<file_match> search_files(FileManager &manager, const QString &query = {},
                                 file_search_target target = file_search_target::names,
                                 const QHash<QString, usage_record> &usage = {}, int limit = 30,
                                 const file_collection &collection = {}) {
    return wait_for_result<QVector<file_match>>([&](QObject *receiver, auto completed) {
        manager.search(
            query, 1, receiver, [completed](quint64, QVector<file_match> rows) { completed(std::move(rows)); },
            std::make_shared<std::atomic<quint64>>(1), usage, {}, false, limit, 0, target, {}, {}, collection);
    });
}

QVector<file_match> saved_files(FileManager &manager) {
    return wait_for_result<QVector<file_match>>(
        [&](QObject *receiver, auto completed) { manager.saved_files(receiver, completed); });
}

QHash<QString, qint64> directory_dates(FileManager &manager, const QString &path) {
    return wait_for_result<QHash<QString, qint64>>(
        [&](QObject *receiver, auto completed) { manager.directory_dates(path, receiver, completed); });
}
}

class FileManagerTest : public QObject {
    Q_OBJECT
private slots:
    void journal_depth_does_not_expand_a_basic_root() {
        QVERIFY(!file_index::depth_permits("", "/folder", -1));
        QVERIFY(!file_index::depth_permits("d:/", "d:/folder", -2));
        QVERIFY(file_index::depth_permits("d:/", "d:/", 0));
        QVERIFY(!file_index::depth_permits("d:/", "d:/work", 0));
        QVERIFY(file_index::depth_permits("d:/", "d:/work", 1));
        QVERIFY(!file_index::depth_permits("d:/", "d:/work/archive", 1));
        QVERIFY(file_index::depth_permits("d:/work", "d:/work/archive/2025", -1));
        QVERIFY(!file_index::depth_permits("d:/work", "d:/work-other", -1));
        QVERIFY(!file_index::depth_permits("d:/", "e:/work", -1));
    }

    void journal_commit_is_conditional_on_the_original_scope_and_all_rows() {
        sqlite3 *raw = nullptr;
        QCOMPARE(sqlite3_open(":memory:", &raw), SQLITE_OK);
        file_index::connection db(raw, sqlite3_close);
        foradeck::sqlite_execute(raw, "CREATE TABLE index_journals(scope,root,position,PRIMARY KEY(scope,root));"
                                      "INSERT INTO index_journals VALUES('s','a',x'01'),('s','b',x'02')");
        const auto cursor = [&] {
            foradeck::SqliteStatement row(raw, "SELECT position FROM index_journals WHERE scope='s' AND root='a'");
            return row.next() ? row.blob(0) : QByteArray{};
        };
        const auto old = cursor();
        const auto next = QByteArray::fromHex("03");
        const auto running = [] { return false; };
        const QVector<file_index::journal_update> page{{"a", old, next}, {"b", QByteArray::fromHex("02"), next}};
        QVERIFY(!file_index::advance_journals(raw, "other", page, running));
        int calls = 0;
        QVERIFY(!file_index::advance_journals(raw, "s", page, [&] { return ++calls >= 3; }));
        QCOMPARE(cursor(), old);
        QVERIFY(!file_index::advance_journals(raw, "s", {{"a", old, next}, {"b", old, next}}, running));
        QCOMPARE(cursor(), old);
        QVERIFY(file_index::advance_journals(raw, "s", page, running));
        QCOMPARE(cursor(), next);
        QVERIFY(!file_index::advance_journals(raw, "s", page, running));
        QCOMPARE(cursor(), next);
        QVERIFY(file_index::journal_binding("/one/files", "s") != file_index::journal_binding("/two/files", "s"));
        QVERIFY(file_index::journal_binding("/one/files", "s") != file_index::journal_binding("/one/files", "t"));
    }

    void migration_preserves_saved_paths_and_reschedules_missing_metadata() {
        sqlite3 *raw = nullptr;
        QCOMPARE(sqlite3_open(":memory:", &raw), SQLITE_OK);
        file_index::connection db(raw, sqlite3_close);
        foradeck::sqlite_execute(raw, "CREATE TABLE files(path TEXT PRIMARY KEY,name TEXT,scope TEXT,seen INTEGER);"
                                      "CREATE TABLE saved(path TEXT PRIMARY KEY);"
                                      "CREATE TABLE scan_state(scope TEXT PRIMARY KEY,completed INTEGER);"
                                      "INSERT INTO scan_state VALUES('scope',123);"
                                      "INSERT INTO saved VALUES('Report.txt');"
                                      "INSERT INTO files VALUES('Report.txt','Report.txt','scope',123)");
        file_index::prepare_catalog(raw);
        file_index::prepare_catalog(raw);
        foradeck::SqliteStatement stored(
            raw, "SELECT added,created,normalized,empty_directory,(SELECT count(*) FROM scan_state) "
                 "FROM files JOIN saved USING(path)");
        QVERIFY(stored.next());
        QCOMPARE(stored.number(0), 123);
        QCOMPARE(stored.number(1), 0);
        QVERIFY(stored.qtext(2).isEmpty());
        QCOMPARE(stored.number(3), -1);
        QCOMPARE(stored.number(4), 0);
    }
    void moving_indexes_accounts_for_sidecars_and_never_borrows_model_space() {
        constexpr qint64 reserve = 16 * 1024 * 1024;
        const index_storage::footprint sizes{100, 200, 70, 900, 500, 40};
        QVERIFY(!index_storage::fits(reserve + 369, sizes));
        QVERIFY(index_storage::fits(reserve + 370, sizes));
        QVERIFY(!index_storage::fits(-1, {}));
        QVERIFY(!index_storage::fits(100, {0, -1, 0}));
        QCOMPARE(index_storage::content_path("/drive/dedicated/file-index.sqlite"),
                 QString("/drive/dedicated/content-index.sqlite"));
        QVERIFY(index_storage::content_path({}).isEmpty());
    }
    void name_postings_commit_with_the_revision() {
        sqlite3 *raw = nullptr;
        QCOMPARE(sqlite3_open(":memory:", &raw), SQLITE_OK);
        file_index::connection db(raw, sqlite3_close);
        foradeck::sqlite_execute(
            raw, "CREATE TABLE files(path TEXT PRIMARY KEY,name TEXT,scope TEXT,seen INTEGER,added INTEGER,"
                 "volume_root TEXT,volume_device TEXT,size INTEGER,modified INTEGER,revision INTEGER,observed INTEGER,"
                 "normalized TEXT,parent TEXT,created INTEGER,directory INTEGER,empty_directory INTEGER)");
        file_index::prepare_names(raw);
        const file_index::entry first{"/src/draft.cpp", "draft.cpp", "/", "disk", 20, 4, 5, 1};
        auto fresh = first;
        fresh.name = QStringLiteral("Проект.cpp");
        fresh.revision = 7;
        file_index::write_entries(raw, "one", {first}, 12, false);
        file_index::write_entries(raw, "one", {fresh}, 15, true);
        int checks = 0;
        file_index::write_entries(raw, "one", {first}, 16, true, [&] { return ++checks > 1; });
        QCOMPARE(checks, 2);
        file_index::write_entries(raw, "one", {first}, 13, false);
        {
            foradeck::SqliteStatement hit(raw, "SELECT name,created,added,revision FROM files WHERE rowid IN "
                                               "(SELECT rowid FROM name_parts WHERE name_parts MATCH ?)");
            hit.bind(1, QStringLiteral("про"));
            QVERIFY(hit.next());
            QCOMPARE(hit.qtext(0), fresh.name);
            QCOMPARE(hit.number(1), 1);
            QCOMPARE(hit.number(2), 12);
            QCOMPARE(hit.number(3), 7);
            QVERIFY(!hit.next());
            hit.reset();
            hit.bind(1, "dra");
            QVERIFY(!hit.next());
        }
        foradeck::sqlite_execute(
            raw, "DELETE FROM files; INSERT INTO name_parts(name_parts,rank) VALUES('integrity-check',1)");
        foradeck::SqliteStatement removed(raw, "SELECT rowid FROM name_parts WHERE name_parts MATCH 'cpp'");
        QVERIFY(!removed.next());
    }
    void metadata_only_extensions_do_not_grant_open_access() {
        for (const auto &type : {"cpp", "h", "zip", "7z"}) {
            file_match item;
            item.name = "demo." + QString::fromLatin1(type);
            item.path = "/work/" + item.name;
            item.extension = type;
            QCOMPARE(FileManager::filter_matches("*." + item.extension, {item}).size(), 1);
            QVERIFY(!FileManager::supports_file_extension(item.extension));
        }
    }
    void candidate_index_is_a_superset_of_direct_matches() {
        sqlite3 *raw = nullptr;
        QCOMPARE(sqlite3_open(":memory:", &raw), SQLITE_OK);
        file_index::connection db(raw, sqlite3_close);
        foradeck::sqlite_execute(raw, "CREATE TABLE files(name TEXT, normalized TEXT, scope TEXT)");
        file_index::prepare_names(raw);
        const auto long_name = QString(95, 'x') + QString::fromUcs4(U"\U0001F9EA") + "tail";
        const QStringList names{"Проект.cpp",    "project notes.txt", "Report  final.txt",
                                "report-12.PDF", "report[4].pdf",     "данные.h",
                                "ab\"cd.txt",    "Исходники",         long_name + ".zip"};
        foradeck::SqliteStatement add(raw, "INSERT INTO files(name,normalized,scope) VALUES(?,?,'one')");
        for (const auto &name : names) {
            add.bind(1, name);
            add.bind(2, name.normalized(QString::NormalizationForm_C).toCaseFolded().simplified());
            add.next();
            add.reset();
        }
        foradeck::sqlite_execute(
            raw, "INSERT INTO files VALUES('old-cache.txt','','one'),('hidden.cpp','hidden.cpp','other')");
        const auto candidates = [&](const QString &text, const QString &mask = {},
                                    const std::optional<QString> &exact = {}) {
            const file_index::name_lookup lookup(text, mask, exact);
            const auto sql = QByteArray("SELECT f.name FROM files f WHERE f.scope=?1") + lookup.predicate;
            foradeck::SqliteStatement rows(raw, sql.constData());
            rows.bind(1, "one");
            for (int i = 0; i < lookup.parameters.size(); ++i)
                rows.bind(i + 2, lookup.parameters.at(i));
            QSet<QString> result;
            while (rows.next())
                result.insert(rows.qtext(0));
            return result;
        };
        for (const auto &text : QStringList{"про", "Проект", "ghjtrn", "gh", "o", "project notes", "исход", "aB\"cD",
                                            "проект #work", long_name}) {
            const auto hits = candidates(text);
            const SearchQuery query(text);
            bool matched = false;
            for (const auto &name : names) {
                if (query.rank(SearchQuery::prepare(name, {}, {"work"}), false) < 0)
                    continue;
                matched = true;
                QVERIFY2(hits.contains(name), qPrintable(text));
            }
            QVERIFY2(matched, qPrintable(text));
            QVERIFY(hits.contains("old-cache.txt"));
            QVERIFY(!hits.contains("hidden.cpp"));
        }
        for (const auto &mask : QStringList{"ПРО*", "report-??.pdf", "Report[?].pdf", "*.H", "*notes*"}) {
            const auto hits = candidates({}, mask);
            const auto regex = search_query::file_pattern(mask);
            QVERIFY(regex);
            for (const auto &name : names)
                if (regex->match(name).hasMatch())
                    QVERIFY2(hits.contains(name), qPrintable(mask));
        }
        QVERIFY(candidates({}, {}, "Report  final.txt").contains("Report  final.txt"));
        QVERIFY(!candidates({}, {}, "Report  final.txt").contains("project notes.txt"));
        QVERIFY(!candidates("проект").contains("report-12.PDF"));
        QVERIFY(!candidates({}, "report-??.pdf").contains("report[4].pdf"));
    }

    void short_extensions_keep_partial_names_and_layout_correction() {
        const auto named = [](const QString &name) {
            file_match row;
            row.name = name;
            row.path = "/project/" + name;
            row.extension = QFileInfo(name).suffix().toLower();
            return row;
        };
        for (const auto &[query, name] : QList<QPair<QString, QString>>{{"go", "goals.pdf"},
                                                                        {"c", "cat.png"},
                                                                        {"h", "hello.txt"},
                                                                        {"m", "music.txt"},
                                                                        {"py", "python.md"},
                                                                        {"js", "json.txt"},
                                                                        {"с", "смета.txt"},
                                                                        {"р", "расчёт.pdf"},
                                                                        {"плюс", "плюс.pdf"},
                                                                        {"ghjtrn", "проект.txt"}}) {
            const auto file = named(name);
            QCOMPARE(FileManager::filter_matches(query, {file}).size(), 1);
            QCOMPARE(FileManager::content_phrase(query), query);
        }
        const QVector<file_match> files{named("goals.pdf"), named("sample.go"), named("main.CPP"), named("main.h")};
        for (const auto &query : QStringList{".cpp", ".сзз", "*.cpp", "main.cpp"})
            QCOMPARE(FileManager::filter_matches(query, files).value(0).name, QString("main.CPP"));
        QCOMPARE(FileManager::filter_matches(".go", files).size(), 1);
        QCOMPARE(FileManager::filter_matches("go", files).size(), 2);
        const auto initials = named("Visual Studio Code.txt");
        const auto direct = named("vsc.txt");
        QCOMPARE(FileManager::filter_matches("vsc", {initials, direct}).size(), 1);
        QCOMPARE(FileManager::filter_matches("vsc", {initials}).size(), 1);
        QCOMPARE(FileManager::filter_matches("PDF", files).size(), 1);
        QCOMPARE(FileManager::filter_matches("зва", files).size(), 1);
        QCOMPARE(FileManager::content_phrase("go notes today"), QString("go notes"));
        QCOMPARE(FileManager::content_phrase(".go notes today"), QString("notes"));
    }

    void directory_previews_obey_the_same_file_only_filters() {
        file_match folder;
        folder.path = "/docs/notes.cpp";
        folder.name = "notes.cpp";
        folder.directory = true;
        folder.modified = QDateTime::currentMSecsSinceEpoch();
        auto file = folder;
        file.path = "/docs/other/notes.cpp";
        file.directory = false;
        file.extension = "cpp";
        const QVector<file_match> entries{folder, file};
        QCOMPARE(FileManager::filter_matches("notes", entries).size(), 2);
        for (const auto &query : QStringList{"", "today", ".cpp", "notes.cpp"}) {
            const auto matches = FileManager::filter_matches(query, entries);
            QCOMPARE(matches.size(), 1);
            QVERIFY(!matches.first().directory);
        }
        file_collection rule;
        rule.extensions.insert("cpp");
        QCOMPARE(FileManager::filter_matches("notes", entries, rule).size(), 1);
        rule.excluded.insert(normalized_path(file.path));
        QVERIFY(FileManager::filter_matches("notes", entries, rule).isEmpty());
    }

    void expression_filters_precede_ranking_and_preserve_unknown_values() {
        const auto file = [](const QString &path, qint64 bytes) {
            file_match item;
            item.path = path;
            item.name = path.section('/', -1);
            item.size = bytes;
            return item;
        };
        auto movie = file("D:/Games/trip.MP4", 5000000001LL);
        movie.tags = {"Work"};
        const auto clip = file("D:/Games/trip.mkv", 5000000000LL);
        const auto song = file("D:/Temp/theme.ogg", 100000000);
        const auto cover = file("D:/GamesOld/cover.png", 1000000000);
        const auto report = file("D:/My Games/report-10.txt", 0);
        const auto cpp = file("D:/Games/src/test.CPP", 5000);
        const auto header = file("D:/Games/src/test.h", 5000);
        const QVector<file_match> files{movie, clip, song, cover, report, cpp, header};
        const auto find = [&](const QString &query) { return FileManager::filter_matches(query, files); };
        QCOMPARE(find("*.mp4").size(), 1);
        QCOMPARE(find("report-??.txt").size(), 1);
        QCOMPARE(find("size:>5gb").value(0).name, movie.name);
        QCOMPARE(find("size:>5gb").size(), 1);
        QCOMPARE(find("size:100mb..1gb").size(), 2);
        QCOMPARE(find("size:>5GiB").size(), 0);
        QCOMPARE(find("ext:cpp;h").size(), 2);
        QCOMPARE(find("video:").size(), 2);
        QCOMPARE(find("video: #work -#draft").size(), 1);
        QCOMPARE(find("audio:").size(), 1);
        QCOMPARE(find("picture:").size(), 1);
        QCOMPARE(find("NOT NOT video:").size(), 2);
        QCOMPARE(find(R"(path:D:\Games)").size(), 4);
        QCOMPARE(find(R"(path:"D:\My Games")").size(), 1);
        QCOMPARE(find(R"((ext:mp4;mkv OR audio:) AND NOT path:"D:\Temp")").size(), 2);
        QCOMPARE(find("video: OR audio: AND size:>1gb").size(), 2);
        QCOMPARE(find("NOT (video: OR audio:) AND NOT empty:").size(), 3);
        QCOMPARE(find("empty:").value(0).name, report.name);
        QCOMPARE(find("duplicate:").size(), 0);
        QCOMPARE(find("NOT duplicate:").size(), 0);
        QCOMPARE(find("NOT dc:yesterday").size(), 0);
        QCOMPARE(find("size:>5bad").size(), 0);
        QCOMPARE(FileManager::content_phrase("video: size:>500mb поездка на море"), QString("поездка на море"));
        QCOMPARE(FileManager::content_phrase("video: вчера \"Order #452\" #work"), QString("\"Order #452\""));
        auto group = file("D:/Games/empty", 0);
        group.directory = true;
        QVERIFY(FileManager::filter_matches("empty:", {group}).isEmpty());
        QVERIFY(FileManager::filter_matches("NOT empty:", {group}).isEmpty());
        group.empty_directory = true;
        QCOMPARE(FileManager::filter_matches("empty:", {group}).size(), 1);
        group.empty_directory = false;
        QCOMPARE(FileManager::filter_matches("NOT empty:", {group}).size(), 1);
        group.available = false;
        QVERIFY(FileManager::filter_matches("NOT empty:", {group}).isEmpty());
        const auto duplicate = search_query::parse_file_expression("duplicate:").branches.first();
        QVERIFY(!duplicate.accepts(cpp));
        QVERIFY(!duplicate.accepts(header, false));
        QVERIFY(duplicate.accepts(cpp, true));
    }

    void natural_queries_match_the_same_local_names_as_explicit_filters() {
        const auto entry = [](const QString &name, qint64 size) {
            file_match item;
            item.name = name;
            item.path = "/files/" + name;
            item.size = size;
            return item;
        };
        const QVector<file_match> files{entry("Order #452.mp4", 5000000001LL),
                                        entry("Order 452.mkv", 5000000000LL),
                                        entry("Order #452.pdf", 5000000001LL),
                                        entry("Order #452.webm", -1),
                                        entry("вчера май.txt", 1),
                                        entry("май вчера.txt", 2),
                                        entry("photo larger than 5 GB 01.txt", 3)};
        const auto names = [&](const QString &text) {
            QStringList result;
            for (const auto &match : FileManager::filter_matches(text, files))
                result.append(match.name);
            return result;
        };
        const auto large = names("video: size:>5GB");
        QCOMPARE(large, QStringList{"Order #452.mp4"});
        QCOMPARE(names("Найди все видео больше пяти гигабайт"), large);
        QCOMPARE(names("Videos larger than 5 GB"), large);
        QCOMPARE(names("Видео не больше пяти гигабайт"), QStringList{"Order 452.mkv"});
        QCOMPARE(names("Videos over five GB \"Order #452\""), large);
        QCOMPARE(names("\"вчера май\""), QStringList{"вчера май.txt"});
        QCOMPARE(names("photo larger than 5 GB ??.txt"), QStringList{"photo larger than 5 GB 01.txt"});
        QCOMPARE(FileManager::content_phrase("Видео за последний месяц, где мы обсуждали экзамены"),
                 QString("мы обсуждали экзамены"));
        QCOMPARE(FileManager::content_phrase("Видео за последний месяц, где мы не обсуждали экзамены #work"),
                 QString("мы не обсуждали экзамены"));
    }

    void natural_dates_filter_the_requested_metadata_only() {
        using namespace search_query;
        const auto zone = QTimeZone::utc();
        const QDateTime now(QDate(2024, 2, 29), QTime(12, 0), zone);
        const auto older = parse_file_expression("Все архивы старше года", now);
        QCOMPARE(older.branches.size(), 1);
        const auto cutoff = QDate(2023, 2, 28).startOfDay(zone).toMSecsSinceEpoch();
        file_match item;
        item.modified = cutoff - 1;
        item.added = now.toMSecsSinceEpoch();
        for (const auto &extension : QStringList{"zip", "7z", "tar", "gz"}) {
            item.extension = extension;
            QVERIFY(older.branches.first().accepts(item));
        }
        item.modified = cutoff;
        QVERIFY(!older.branches.first().accepts(item));
        item.modified = cutoff - 1;
        item.extension = "pdf";
        QVERIFY(!older.branches.first().accepts(item));

        const auto edited = parse_file_expression("Документы, которые я изменял вчера", now);
        const auto created = parse_file_expression("Documents I created yesterday", now);
        QCOMPARE(edited.branches.size(), 1);
        QCOMPARE(created.branches.size(), 1);
        item.added = now.addDays(-1).toMSecsSinceEpoch();
        QVERIFY(!edited.branches.first().accepts(item));
        QVERIFY(!created.branches.first().accepts(item));
        item.created = item.added;
        QVERIFY(created.branches.first().accepts(item));
        QVERIFY(!edited.branches.first().accepts(item));
        item.modified = item.added;
        QVERIFY(edited.branches.first().accepts(item));
    }

    void file_creation_date_is_distinct_from_index_time() {
        const QDateTime now(QDate(2024, 3, 1), QTime(12, 0), QTimeZone::utc());
        const auto today = now.date().startOfDay(QTimeZone::utc()).toMSecsSinceEpoch();
        const auto created = search_query::parse_file_expression("dc:yesterday", now).branches.first();
        const auto modified = search_query::parse_file_expression("dm:today", now).branches.first();
        file_match match;
        match.modified = today;
        match.added = today - 1;
        QVERIFY(modified.accepts(match));
        QVERIFY(!created.accepts(match));
        match.created = today - 1;
        QVERIFY(created.accepts(match));
        match.created = today;
        QVERIFY(!created.accepts(match));
        match.modified = today + 86400000;
        QVERIFY(!modified.accepts(match));
    }

    void accepted_content_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QByteArray>("contents");
        QTest::addColumn<bool>("accepted");
        QTest::newRow("uppercase-document") << "draft.PDF" << QByteArray("%PDF") << true;
        QTest::newRow("utf16-text") << "notes.txt" << QByteArray::fromHex("fffe4100") << true;
        QTest::newRow("binary-media") << "model.blend" << QByteArray::fromHex("4200") << true;
        QTest::newRow("binary-text") << "notes.txt" << QByteArray::fromHex("410042") << false;
        QTest::newRow("hidden-name") << ".draft.txt" << QByteArray("notes") << false;
        QTest::newRow("editor-lock") << "~draft.docx" << QByteArray("notes") << false;
        QTest::newRow("temporary-download") << "draft.part.pdf" << QByteArray("%PDF") << false;
        QTest::newRow("partial-browser-download") << "draft.crdownload.pdf" << QByteArray("%PDF") << false;
        QTest::newRow("unsupported-type") << "notes.bin" << QByteArray("notes") << false;
        QTest::newRow("renamed-windows-binary") << "draft.pdf" << QByteArray("MZ") << false;
        QTest::newRow("renamed-linux-binary") << "draft.pdf" << QByteArray::fromHex("7f454c46") << false;
        QTest::newRow("renamed-database") << "draft.pdf" << QByteArray("SQLite format 3") << false;
    }

    void accepted_content() {
        QFETCH(QString, name);
        QFETCH(QByteArray, contents);
        QFETCH(bool, accepted);
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto path = temporary.filePath(name);
        QVERIFY(write_file(path, contents));
        QCOMPARE(FileManager::accepts_file(path), accepted);
        QCOMPARE(FileManager::can_open(path), accepted);
    }

    void transfer_replaces_only_checked_saved_links_together() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto first = temporary.filePath("offline/draft.txt");
        const auto second = temporary.filePath("local/draft.txt");
        const auto keep = temporary.filePath("local/keep.txt");
        const auto first_copy = temporary.filePath("new/draft.txt");
        const auto second_copy = temporary.filePath("other/draft.txt");
        const auto blocked = temporary.filePath("other/blocked.txt");
        QVERIFY(write_file(second));
        QVERIFY(write_file(keep));
        QVERIFY(write_file(first_copy));
        QVERIFY(write_file(second_copy));
        QVERIFY(write_file(blocked, "MZ"));
        FileManager manager(temporary.path(), {first, second, keep});
        manager.update_metadata(first, {"Drafts"}, true);
        manager.update_metadata(second, {"Old"}, true);
        manager.update_metadata(second_copy, {"Local"}, false);
        QSignalSpy updated(&manager, &FileManager::saved_paths_changed);
        QSignalSpy metadata(&manager, &FileManager::metadata_changed);
        const auto before = manager.persisted_saved_paths();
        const auto replace = [&](const QHash<QString, QString> &paths, std::function<bool(const QString &)> check) {
            return wait_for_result<file_save_result>([&](QObject *receiver, auto completed) {
                manager.replace_saved_paths(paths, std::move(check), receiver, completed);
            });
        };
        const auto allowed = [](const QString &) { return true; };
        const QHash<QString, QString> both{{first, first_copy}, {second, second_copy}};
        QVERIFY(!replace({}, allowed).error.isEmpty());
        QVERIFY(!replace(both, {}).error.isEmpty());
        QVERIFY(!replace({{first, first_copy}, {second, first_copy}}, allowed).error.isEmpty());
        QVERIFY(!replace({{first, first_copy}, {keep, blocked}}, allowed).error.isEmpty());
        QVERIFY(!replace({{first, keep}}, allowed).error.isEmpty());
        QVERIFY(!replace({{second, second}}, allowed).error.isEmpty());
        QVERIFY(!replace({{first_copy, second_copy}}, allowed).error.isEmpty());
        QVERIFY(!replace({{first, "draft.txt"}}, allowed).error.isEmpty());
        const auto stale = replace(both, [count = 0](const QString &) mutable { return ++count <= 2; });
        QVERIFY(!stale.error.isEmpty());
        QVERIFY(stale.added.isEmpty());
        QCOMPARE(manager.persisted_saved_paths(), before);
        QCOMPARE(manager.saved_path_keys(), QSet<QString>(before.cbegin(), before.cend()));
        QCOMPARE(updated.count(), 0);
        QCOMPARE(metadata.count(), 0);
        QVERIFY(!manager.is_favorite(first_copy));
        const auto success = replace(both, allowed);
        QVERIFY2(success.error.isEmpty(), qPrintable(success.error));
        QCOMPARE(success.added.size(), 2);
        const QSet<QString> expected{FileManager::saved_path_identity(first_copy),
                                     FileManager::saved_path_identity(second_copy),
                                     FileManager::saved_path_identity(keep)};
        QCOMPARE(manager.saved_path_keys(), expected);
        const auto persisted = manager.persisted_saved_paths();
        QCOMPARE(QSet<QString>(persisted.cbegin(), persisted.cend()), expected);
        QCOMPARE(updated.count(), 1);
        QCOMPARE(metadata.count(), 1);
        QVERIFY(manager.is_favorite(first));
        QVERIFY(manager.is_favorite(first_copy));
        QCOMPARE(manager.tags_for(first_copy), QStringList{"Drafts"});
        QVERIFY(!manager.is_favorite(second_copy));
        QCOMPARE(manager.tags_for(second_copy), QStringList{"Local"});
        QVERIFY(!manager.is_saving());
        QVERIFY(!manager.is_enabled());
        QVERIFY(!QFileInfo::exists(first));
        QVERIFY(QFileInfo::exists(second));
    }

    void batch_save_reports_each_path_and_keeps_overlapping_writes() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto first = temporary.filePath("one/draft.txt");
        const auto second = temporary.filePath("two/draft.txt");
        const auto third = temporary.filePath("third.txt");
        const auto excluded = temporary.filePath("excluded.exe");
        QVERIFY(write_file(first));
        QVERIFY(write_file(second));
        QVERIFY(write_file(third));
        QVERIFY(write_file(excluded));
        FileManager manager(temporary.path());
        QSignalSpy updated(&manager, &FileManager::saved_paths_changed);
        QObject receiver;
        std::optional<file_save_result> initial;
        std::optional<file_save_result> overlap;
        manager.save_files({first, first, second, excluded}, &receiver,
                           [&](file_save_result result) { initial = std::move(result); });
        manager.save_files({second, third}, &receiver, [&](file_save_result result) { overlap = std::move(result); });
        QTRY_VERIFY(initial && overlap);
        QCOMPARE(initial->added.size(), 2);
        QCOMPARE(initial->rejected.size(), 1);
        QCOMPARE(overlap->already_saved.size(), 1);
        QCOMPARE(overlap->added.size(), 1);
        QCOMPARE(updated.size(), 2);
        QCOMPARE(manager.persisted_saved_paths().size(), 3);
        manager.update_saved_files({first, second}, false, nullptr);
        QTRY_VERIFY(!manager.is_saving());
        QCOMPARE(manager.persisted_saved_paths(), QStringList{FileManager::saved_path_identity(third)});
        manager.update_saved_files({first, excluded, second}, true, nullptr);
        QTRY_VERIFY(!manager.is_saving());
        QCOMPARE(manager.persisted_saved_paths().size(), 3);
        QVERIFY(!manager.saved_path_keys().contains(FileManager::saved_path_identity(excluded)));
        const auto removed = wait_for_result<file_save_result>(
            [&](QObject *owner, auto done) { manager.update_saved_files({second, first}, false, owner, done); });
        QVERIFY(removed.error.isEmpty());
        QCOMPARE(manager.persisted_saved_paths(), QStringList{FileManager::saved_path_identity(third)});
        QCOMPARE(updated.size(), 5);
    }

    void batch_rolls_back_and_can_retry_after_write_error() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto first = temporary.filePath("first.txt");
        const auto blocked = temporary.filePath("blocked.txt");
        const auto vanished = temporary.filePath("vanished.txt");
        QVERIFY(write_file(first));
        QVERIFY(write_file(blocked));
        QVERIFY(write_file(vanished));
        FileManager manager(temporary.path());
        const auto inspected = wait_for_result<file_save_result>(
            [&](QObject *receiver, auto completed) { manager.inspect_saved_files({vanished}, receiver, completed); });
        QCOMPARE(inspected.added, QStringList{FileManager::saved_path_identity(vanished)});
        QVERIFY(QFile::remove(vanished));
        sqlite3 *raw = nullptr;
        QCOMPARE(sqlite3_open(temporary.filePath("file-index.sqlite").toUtf8().constData(), &raw), SQLITE_OK);
        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
        foradeck::sqlite_execute(db.get(), "CREATE TRIGGER blocked_document BEFORE INSERT ON saved "
                                           "WHEN NEW.path LIKE '%/blocked.txt' "
                                           "BEGIN SELECT RAISE(ABORT, 'blocked document'); END");
        QSignalSpy updated(&manager, &FileManager::saved_paths_changed);
        const auto failure = wait_for_result<file_save_result>([&](QObject *receiver, auto completed) {
            manager.save_files({first, blocked, vanished}, receiver, completed);
        });
        QVERIFY(failure.error.contains("blocked document"));
        QVERIFY(failure.added.isEmpty());
        QVERIFY(manager.persisted_saved_paths().isEmpty());
        QCOMPARE(updated.size(), 0);
        foradeck::sqlite_execute(db.get(), "DROP TRIGGER blocked_document");
        const auto retry = wait_for_result<file_save_result>([&](QObject *receiver, auto completed) {
            manager.save_files({first, blocked, vanished}, receiver, completed);
        });
        QVERIFY(retry.error.isEmpty());
        QCOMPARE(retry.added.size(), 2);
        QVERIFY(retry.rejected.contains(FileManager::saved_path_identity(vanished)));
        QCOMPARE(updated.size(), 1);
        QCOMPARE(manager.persisted_saved_paths().size(), 2);
    }

    void closing_receiver_does_not_cancel_confirmed_write() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto path = temporary.filePath("notes.txt");
        QVERIFY(write_file(path));
        QStringList paths;
        {
            FileManager manager(temporary.path());
            {
                QObject receiver;
                manager.save_files({path}, &receiver,
                                   [](file_save_result) { QFAIL("A destroyed receiver must not see the result"); });
            }
            manager.shutdown();
            QCoreApplication::processEvents();
            paths = manager.persisted_saved_paths();
            QCOMPARE(paths, QStringList{FileManager::saved_path_identity(path)});
        }
        FileManager restored(temporary.path(), paths);
        QCOMPARE(restored.persisted_saved_paths(), QStringList{FileManager::saved_path_identity(path)});
    }

    void restored_profile_retries_saved_links_without_importing_the_old_index() {
        QTemporaryDir temporary(QDir::current().filePath("restore-links-XXXXXX"));
        QVERIFY(temporary.isValid());
        const auto root = temporary.filePath("documents");
        const auto old = FileManager::saved_path_identity(root + "/old.txt");
        const auto restored = FileManager::saved_path_identity(root + "/restored.txt");
        const auto added = FileManager::saved_path_identity(temporary.filePath("third.txt"));
        QVERIFY(write_file(added));
        QVERIFY(write_file(old, "needle"));
        QVERIFY(write_file(restored, "needle"));
        {
            FileManager previous(temporary.path(), {old});
            QCOMPARE(previous.persisted_saved_paths().size(), 1);
            previous.configure(file_search_mode::selected, {root}, {}, {true, {root}});
            QTRY_COMPARE_WITH_TIMEOUT(previous.analysis_progress().ready, 2, 15000);
        }
        sqlite3 *raw = nullptr;
        QCOMPARE(sqlite3_open(temporary.filePath("file-index.sqlite").toUtf8().constData(), &raw), SQLITE_OK);
        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
        foradeck::sqlite_execute(raw, "CREATE TRIGGER blocked_restore BEFORE INSERT ON saved "
                                      "WHEN NEW.path LIKE '%/restored.txt' "
                                      "BEGIN SELECT RAISE(ABORT, 'blocked restore'); END");
        QStringList persisted;
        {
            FileManager manager(temporary.path(), {restored});
            QVERIFY(manager.status().contains("blocked restore"));
            QCOMPARE(manager.saved_path_keys(), QSet<QString>{restored});
            QCOMPARE(manager.persisted_saved_paths(), QStringList{restored});
            QSignalSpy updates(&manager, &FileManager::saved_paths_changed);
            manager.configure(file_search_mode::selected, {root}, {}, {true, {root}, true});
            for (const auto target : {file_search_target::documents, file_search_target::everywhere}) {
                const auto hits = search_files(manager, "needle", target);
                QCOMPARE(hits.size(), 2);
                for (const auto &hit : hits) {
                    QVERIFY(hit.by_content());
                    QCOMPARE(hit.saved, hit.path == restored);
                }
            }
            manager.set_saved(added, true);
            QTRY_VERIFY(!manager.is_saving());
            QCOMPARE(updates.size(), 0);
            foradeck::sqlite_execute(raw, "DROP TRIGGER blocked_restore");
            manager.set_saved(added, true);
            manager.shutdown();
            QCOMPARE(updates.size(), 1);
            persisted = updates.first().first().toStringList();
            QCOMPARE(persisted, QStringList({restored, added}));
            QCOMPARE(manager.persisted_saved_paths(), persisted);
        }
        FileManager reopened(temporary.path(), persisted);
        QCOMPARE(reopened.persisted_saved_paths(), QStringList({restored, added}));
    }

    void shutdown_applies_transfer_once_and_inherits_metadata_after_last_tag_is_removed() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto from = temporary.filePath("old.txt");
        const auto to = temporary.filePath("new.txt");
        QVERIFY(write_file(to));
        QStringList paths;
        QVariantMap metadata;
        int publications = 0;
        {
            FileManager manager(temporary.path(), {from});
            manager.update_metadata(from, {"Project"}, true);
            manager.update_metadata(to, {"Unused"}, false);
            manager.rename_tag("Unused", {});
            QVERIFY(!manager.metadata_values().contains(FileManager::saved_path_identity(to)));
            connect(&manager, &FileManager::saved_paths_changed, this, [&](const QStringList &updated) {
                paths = updated;
                metadata = manager.metadata_values();
                ++publications;
            });
            manager.replace_saved_paths(
                {{from, to}}, [](const QString &) { return true; }, this,
                [](file_save_result) { QFAIL("UI must not run while closing"); });
            manager.shutdown();
            QCOMPARE(publications, 1);
            QCoreApplication::processEvents();
            QCOMPARE(publications, 1);
            QVERIFY(!manager.is_saving());
        }
        FileManager reopened(temporary.path(), paths);
        reopened.restore_metadata(metadata);
        QCOMPARE(reopened.persisted_saved_paths(), QStringList{FileManager::saved_path_identity(to)});
        QCOMPARE(reopened.tags_for(to), QStringList{"Project"});
        QVERIFY(reopened.is_favorite(to));
    }

    void saved_paths_survive_restart_independently_of_favorites() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto profile = temporary.filePath("profile");
        const auto path = temporary.filePath("draft.md");
        QVERIFY(write_file(path));
        QStringList paths;
        QVariantMap metadata;
        {
            FileManager manager(profile);
            QSignalSpy saved(&manager, &FileManager::saved_paths_changed);
            manager.update_metadata(path, {"Work"}, true);
            QVERIFY(manager.persisted_saved_paths().isEmpty());
            manager.set_saved(path, true);
            manager.set_saved(path, true);
            QTRY_VERIFY(!manager.is_saving());
            QVERIFY(!saved.isEmpty());
            paths = saved.last().first().toStringList();
            QCOMPARE(paths.size(), 1);
            QCOMPARE(QFileInfo(paths.first()), QFileInfo(path));
            QCOMPARE(manager.persisted_saved_paths(), paths);
            manager.update_metadata(path, {"Work"}, false);
            const auto entries = saved_files(manager);
            QCOMPARE(entries.size(), 1);
            QVERIFY(entries.first().saved);
            QVERIFY(entries.first().available);
            QCOMPARE(entries.first().path, paths.first());
            metadata = manager.metadata_values();
        }
        QVERIFY(QFile::remove(path));
        FileManager restored(profile, paths);
        restored.restore_metadata(metadata);
        QCOMPARE(restored.tags_for(path), QStringList{"Work"});
        QVERIFY(!restored.is_favorite(path));
        const auto entries = saved_files(restored);
        QCOMPARE(entries.size(), 1);
        QCOMPARE(entries.first().path, paths.first());
        QVERIFY(!entries.first().available);
        QVERIFY(!FileManager::can_open(path));
        QVERIFY(write_file(path));
        restored.set_saved(path, false);
        QTRY_VERIFY(!restored.is_saving());
        QVERIFY(saved_files(restored).isEmpty());
        QVERIFY(QFileInfo::exists(path));
        QCOMPARE(restored.tags_for(path), QStringList{"Work"});
    }

    void legacy_saved_link_requires_consent_for_the_same_file() {
        QTemporaryDir directory(QDir::current().filePath("legacy-link-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto path = FileManager::saved_path_identity(directory.filePath("chosen/draft.txt"));
        QVERIFY(write_file(path));
        FileManager files(directory.filePath("profile"), {path});
        QSignalSpy writes(&files, &FileManager::saved_paths_changed);
        QVERIFY(!files.confirm_saved_volume(path, [](bool) { return false; }));
        QVERIFY(files.saved_volume_bindings().isEmpty());
        QCOMPARE(writes.count(), 0);
        bool removed = false;
        QVERIFY(!files.confirm_saved_volume(path, [&](bool) {
            removed = QFile::remove(path);
            return true;
        }));
        QVERIFY(removed);
        QVERIFY(files.saved_volume_bindings().isEmpty());
        QCOMPARE(writes.count(), 0);
        QVERIFY(write_file(path));
        int questions = 0;
        const auto approve = [&](bool identifiable) {
            ++questions;
            return identifiable;
        };
        QVERIFY(files.confirm_saved_volume(path, approve));
        QCOMPARE(writes.count(), 1);
        const auto binding = files.saved_volume_bindings().value(path).toStringList();
        QCOMPARE(binding.size(), 2);
        QVERIFY(files.confirm_saved_volume(path, approve));
        QCOMPARE(questions, 1);
        const auto entries = saved_files(files);
        QCOMPARE(entries.size(), 1);
        QVERIFY(entries.front().available);
        QCOMPARE(entries.front().volume_device, binding.last());
        files.set_saved(path, false);
        QTRY_VERIFY(!files.is_saving());
        QVERIFY(files.saved_volume_bindings().isEmpty());
        QVERIFY(!files.confirm_saved_volume(path, approve));
        QCOMPARE(questions, 1);
    }

    void saved_and_indexed_results_require_the_bound_volume() {
        QTemporaryDir directory(QDir::current().filePath("bound-link-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        const auto path = FileManager::saved_path_identity(root + "/draft.txt");
        QVERIFY(write_file(path));
        const auto profile = directory.filePath("profile");
        QStringList binding;
        {
            FileManager files(profile);
            files.configure(file_search_mode::selected, {root});
            QTRY_VERIFY(!files.indexing_names());
            const auto entry = search_files(files).value(0);
            QVERIFY(entry.available && !entry.volume_root.isEmpty() && !entry.volume_device.isEmpty());
            binding = {entry.volume_root, entry.volume_device};
            files.set_saved(path, true);
            QTRY_VERIFY(!files.is_saving());
            QCOMPARE(files.saved_volume_bindings().value(path).toStringList(), binding);
        }
        for (const bool replaced : {true, false}) {
            auto expected = binding;
            if (replaced)
                expected.last() = "different-volume";
            FileManager files(profile, {path}, nullptr, {{path, expected}});
            files.configure(file_search_mode::selected, {root});
            QTRY_VERIFY(!files.indexing_names());
            QCOMPARE(files.can_open_match(path, {}, {}, false, 0, 0), !replaced);
            QCOMPARE(files.can_open_match(path, binding.first(), binding.last(), false, 0, 0), !replaced);
            bool prompted = false;
            QCOMPARE(files.confirm_saved_volume(path,
                                                [&](bool) {
                                                    prompted = true;
                                                    return true;
                                                }),
                     !replaced);
            QVERIFY(!prompted);
            for (const auto &entries : {saved_files(files), search_files(files)}) {
                QCOMPARE(entries.size(), 1);
                const auto &entry = entries.front();
                QCOMPARE(entry.volume_device, expected.last());
                QCOMPARE(entry.available, !replaced);
                QCOMPARE(FileManager::can_open(entry.path, entry.volume_root, entry.volume_device), !replaced);
            }
        }
    }

    void rejected_save_preserves_other_saved_entries() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto saved = temporary.filePath("saved.txt");
        const auto rejected = temporary.filePath("broken.tmp.txt");
        QVERIFY(write_file(saved));
        QVERIFY(write_file(rejected));
        FileManager manager(temporary.filePath("profile"), {saved});
        QSignalSpy errors(&manager, &FileManager::error);
        manager.set_saved(rejected, true);
        QTRY_VERIFY(!manager.is_saving());
        QCOMPARE(errors.size(), 1);
        const auto entries = saved_files(manager);
        QCOMPARE(entries.size(), 1);
        QCOMPARE(QFileInfo(entries.first().path), QFileInfo(saved));
    }

    void shutdown_finishes_queued_saved_file_changes_in_order() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto first = temporary.filePath("first.txt");
        const auto second = temporary.filePath("second.txt");
        QVERIFY(write_file(first));
        QVERIFY(write_file(second));
        FileManager manager(temporary.filePath("profile"));
        manager.set_saved(first, true);
        manager.set_saved(second, true);
        manager.set_saved(first, false);
        manager.shutdown();
        const auto paths = manager.persisted_saved_paths();
        QCOMPARE(paths.size(), 1);
        QCOMPARE(QFileInfo(paths.first()), QFileInfo(second));
    }

    void excluded_sources_hide_saved_matches_without_removing_saved_paths() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto path = temporary.filePath("report.md");
        QVERIFY(write_file(path));
        FileManagerFixture sources({temporary.path()}, {temporary.path()});
        FileManager manager(temporary.filePath("profile"), {path});
        manager.configure(file_search_mode::basic, {temporary.path()}, {temporary.path()});
        const auto entries = wait_for_result<QVector<file_match>>([&](QObject *receiver, auto completed) {
            const quint64 request = 42;
            manager.search(
                "*.md", request, receiver,
                [completed](quint64 delivered, QVector<file_match> matches) {
                    QCOMPARE(delivered, quint64(42));
                    completed(std::move(matches));
                },
                std::make_shared<std::atomic<quint64>>(request));
        });
        QVERIFY(entries.isEmpty());
        QTRY_VERIFY(manager.status().startsWith("Indexed "));
        QVERIFY(manager.sources().isEmpty());
        manager.configure(file_search_mode::off);
        QVERIFY(!manager.is_enabled());
        const auto saved = saved_files(manager);
        QCOMPARE(saved.size(), 1);
        QCOMPARE(QFileInfo(saved.first().path), QFileInfo(path));
        QVERIFY(saved.first().available);
    }

    void stale_basic_scan_retries_without_scanning_other_sources_on_partial_refresh() {
        QTemporaryDir directory(QDir::current().filePath("scan-retry-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto first = FileManager::saved_path_identity(directory.filePath("first"));
        const auto second = FileManager::saved_path_identity(directory.filePath("second"));
        const auto profile = directory.filePath("profile");
        QVERIFY(write_file(first + "/one.txt"));
        QVERIFY(write_file(second + "/two.txt"));
        FileManagerFixture sources({first, second});
        std::atomic_int outside{0};
        std::atomic_int other{0};
        const auto observe = [&](const QString &path) {
            if (path == second || path.startsWith(second + '/'))
                ++other;
            else if (path != first && !path.startsWith(first + '/'))
                ++outside;
        };
        {
            FileManager files(profile);
            FileManagerFixture::inspect(files, observe);
            files.refresh_after_service_install();
            QVERIFY(!files.indexing_names());
            files.configure(file_search_mode::basic);
            // Installation completes while the first scan still owns the index.
            files.refresh_after_service_install();
            QVERIFY(FileManagerFixture::queued_refresh(files));
            QVERIFY(!FileManagerFixture::permits_drive_change(files));
            QTRY_VERIFY(!files.indexing_names());
            QCOMPARE(files.sources().size(), 2);
            QVERIFY(other.load() > 0);
            other = 0;
            FileManagerFixture::scan(files, {first});
            files.set_saved(first + "/one.txt", true);
            QTRY_VERIFY(!files.indexing_names() && !files.is_saving());
            QCOMPARE(other.load(), 0);
            QCOMPARE(files.persisted_saved_paths(), QStringList{first + "/one.txt"});
            files.refresh_after_service_install();
            QVERIFY(files.indexing_names());
            files.rescan();
            files.refresh_after_service_install();
            QVERIFY(FileManagerFixture::permits_drive_change(files));
            QTRY_VERIFY(!files.indexing_names());
            QVERIFY(other.load() > 0);
        }
        QVERIFY(write_file(second + "/new.txt"));
        const auto set_age = [&](const char *sql) {
            sqlite3 *raw = nullptr;
            const auto opened = sqlite3_open_v2((profile + "/file-index.sqlite").toUtf8().constData(), &raw,
                                                SQLITE_OPEN_READWRITE, nullptr);
            std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
            QCOMPARE(opened, SQLITE_OK);
            foradeck::sqlite_execute(raw, sql);
        };
        set_age("UPDATE scan_state SET completed=0; UPDATE index_sources SET state='needs_refresh'");
        {
            FileManager files(profile);
            FileManagerFixture::inspect(files, observe);
            QSignalSpy indexed(&files, &FileManager::index_refreshed);
            files.configure(file_search_mode::basic);
            QTRY_VERIFY(!files.indexing_names());
            QVERIFY(indexed.isEmpty());
        }
        set_age("UPDATE index_sources SET attempted=1");
        {
            FileManager files(profile);
            FileManagerFixture::inspect(files, observe);
            QSignalSpy indexed(&files, &FileManager::index_refreshed);
            files.configure(file_search_mode::basic);
            QTRY_COMPARE(indexed.size(), 1);
            QCOMPARE(search_files(files, "new.txt").value(0).name, QString("new.txt"));
            files.configure(file_search_mode::selected, {first});
            QTRY_VERIFY(!files.indexing_names());
        }
        QCOMPARE(outside.load(), 0);
    }

    void selected_folders_are_the_entire_scope_even_after_a_previous_scan() {
        QTemporaryDir directory(QDir::current().filePath("selected-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        const auto elsewhere = directory.filePath("chosen-other/outside.txt");
        const auto excluded = root + "/private";
        QVERIFY(write_file(root + "/nested/inside.txt"));
        QVERIFY(write_file(excluded + "/secret.txt"));
        QVERIFY(write_file(elsewhere));
        FileManager files(directory.filePath("profile"), {elsewhere});
        QCOMPARE(FileManager::mode_from_setting("selected"), file_search_mode::selected);
        QSignalSpy indexed(&files, &FileManager::index_refreshed);
        files.configure(file_search_mode::selected, {directory.path()});
        QTRY_COMPARE(indexed.size(), 1);
        QCOMPARE(search_files(files).size(), 3);
        content_settings options;
        options.follow_files = true;
        files.configure(file_search_mode::selected, {root}, {excluded}, options);
        QTRY_COMPARE(indexed.size(), 2);
        QCOMPARE(files.sources().size(), 1);
        QCOMPARE(files.sources().front().root, FileManager::saved_path_identity(root));
        QCOMPARE(search_files(files).size(), 1);
        QCOMPARE(search_files(files).front().name, QString("inside.txt"));
        QCOMPARE(saved_files(files).size(), 1);
        QVERIFY(files.analysis_scope().allows(root + "/nested/inside.txt"));
        QVERIFY(!files.analysis_scope().allows(elsewhere));
        QVERIFY(!files.analysis_scope().allows(excluded + "/secret.txt"));
        files.configure(file_search_mode::selected);
        QTRY_COMPARE(indexed.size(), 3);
        QVERIFY(files.sources().isEmpty());
        QVERIFY(search_files(files).isEmpty());
    }

    void watches_nested_downloads_replacements_and_renames_without_rescanning() {
        QTemporaryDir directory(QDir::current().filePath("watch-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        const auto denied = root + "/ignored";
        QVERIFY(QDir().mkpath(root));
        FileManager files(directory.filePath("profile"));
        QSignalSpy updated(&files, &FileManager::index_refreshed);
        files.configure(file_search_mode::selected, {root}, {denied}, {true, {root}, true});
        QTRY_COMPARE(updated.size(), 1);
        const auto completed = files.sources().front().completed;
        const auto name = root + "/incoming/Новый отчёт.txt";
        QVERIFY(write_file(denied + "/secret.txt"));
        QVERIFY(write_file(root + "/partial.crdownload.pdf"));
        QVERIFY(write_file(name + ".part"));
        QVERIFY(QFile::rename(name + ".part", name));
        QTRY_COMPARE_WITH_TIMEOUT(search_files(files).size(), 1, 6000);
        const auto first = search_files(files).first();
        QCOMPARE(first.name, QString("Новый отчёт.txt"));
        QVERIFY(!first.by_content());
        QVERIFY(!content_index::exists(files.analysis_scope().database));
        const auto count = updated.size();
        QVERIFY(write_file(name, "new data"));
        QTRY_VERIFY_WITH_TIMEOUT(updated.size() > count, 5000);
        const auto second = search_files(files).first();
        QCOMPARE(second.size, 8);
        QCOMPARE(second.added, first.added);
        const auto renamed = root + "/incoming/final.txt";
        QVERIFY(QFile::rename(name, renamed));
        QTRY_COMPARE_WITH_TIMEOUT(search_files(files).value(0).name, QString("final.txt"), 5000);
        QCOMPARE(search_files(files).size(), 1);
        QVERIFY(QDir(root).rename("incoming", "archive"));
        const auto moved = root + "/archive/final.txt";
        QTRY_COMPARE_WITH_TIMEOUT(search_files(files).value(0).path, FileManager::saved_path_identity(moved), 5000);
        QCOMPARE(search_files(files).size(), 1);
        QVERIFY(QFile::remove(moved));
        QTRY_VERIFY_WITH_TIMEOUT(search_files(files).isEmpty(), 5000);
        QCOMPARE(files.sources().front().completed, completed);
        files.configure(file_search_mode::off);
        const auto disabled = updated.size();
        QVERIFY(write_file(root + "/disabled.txt"));
        QTest::qWait(750);
        QCOMPARE(updated.size(), disabled);
        QVERIFY(search_files(files).isEmpty());
    }

    void coalesces_writes_and_does_not_index_a_download_in_progress() {
        QTemporaryDir directory(QDir::current().filePath("download-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        QVERIFY(QDir().mkpath(root));
        FileManager files(directory.filePath("profile"));
        files.configure(file_search_mode::selected, {root});
        QTRY_VERIFY(!files.indexing_names());
        const auto path = root + "/receipt.txt";
        QFile download(path);
        QVERIFY(download.open(QIODevice::WriteOnly));
        for (int part = 0; part < 14; ++part) {
            QCOMPARE(download.write("running"), 7);
            QVERIFY(download.flush());
            QTest::qWait(80);
        }
        QVERIFY(search_files(files).isEmpty());
        download.close();
        QTRY_COMPARE_WITH_TIMEOUT(search_files(files).value(0).size, 98, 5000);

        // A scope change while another file is settling must invalidate the pending write.
        QVERIFY(write_file(root + "/pending.txt"));
        QTest::qWait(250);
        const auto other = directory.filePath("next");
        QVERIFY(write_file(other + "/new.txt"));
        files.configure(file_search_mode::selected, {other});
        QTRY_VERIFY(!files.indexing_names());
        QTest::qWait(550);
        QCOMPARE(search_files(files).size(), 1);
        QCOMPARE(search_files(files).first().name, QString("new.txt"));
    }

    void follows_replacements_at_the_same_root_and_subfolder_paths() {
        QTemporaryDir directory(QDir::current().filePath("watch-rebind-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        const auto replacement = directory.filePath("replacement");
        const auto moved = directory.filePath("outside");
        const auto nested = root + "/same";
        const auto document = nested + "/deep/report.txt";
        const auto next = directory.filePath("next");
        QVERIFY(write_file(document, "originaltext"));
        QVERIFY(write_file(replacement + "/same/deep/report.txt", "replacedtext"));
        QVERIFY(write_file(replacement + "/same/deep/arrived.txt", "newarrival"));
        QVERIFY(write_file(replacement + "/private/secret.txt", "privatecontent"));
        QVERIFY(write_file(next + "/deep/report.txt", "nextversion"));
        QVERIFY(write_file(next + "/deep/latest.txt", "anotherarrival"));
        FileManager files(directory.filePath("profile"));
        content_settings selected{true, {root}};
        selected.features.photos = selected.features.video = false;
        files.configure(file_search_mode::selected, {root}, {root + "/private"}, selected);
        const auto text = [&](const QString &phrase) {
            return search_files(files, phrase, file_search_target::documents);
        };
        QTRY_COMPARE_WITH_TIMEOUT(text("originaltext").size(), 1, 10000);
        // Make sure this exercises an installed watch rather than the first enumeration.
        QVERIFY(write_file(root + "/ready.txt"));
        QTRY_COMPARE_WITH_TIMEOUT(search_files(files).size(), 2, 6000);
        const auto completed = files.sources().front().completed;
        QVERIFY(QDir().rename(root, moved));
        QVERIFY(QDir().rename(replacement, root));
        QTRY_COMPARE_WITH_TIMEOUT(text("newarrival").size(), 1, 8000);
        QCOMPARE(search_files(files, "arrived").size(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(text("replacedtext").size(), 1, 6000);
        QVERIFY(text("originaltext").isEmpty());
        QVERIFY(text("privatecontent").isEmpty());
        QVERIFY(search_files(files, "secret").isEmpty());
        QVERIFY(write_file(document, "editedafter"));
        QTRY_COMPARE_WITH_TIMEOUT(text("editedafter").size(), 1, 6000);

        // The parent receives a single combined event with the same child name.
        QVERIFY(QDir().rename(nested, root + "/private/previous"));
        QVERIFY(QDir().rename(next, nested));
        QTRY_COMPARE_WITH_TIMEOUT(text("anotherarrival").size(), 1, 6000);
        QCOMPARE(search_files(files, "latest").size(), 1);
        QTRY_COMPARE_WITH_TIMEOUT(text("nextversion").size(), 1, 6000);
        QVERIFY(text("editedafter").isEmpty());
        QVERIFY(write_file(moved + "/same/deep/outside.txt", "outsidecontent"));
        QVERIFY(write_file(root + "/private/previous/deep/hidden.txt", "hiddencontent"));
        const auto original_time = QFileInfo(document).lastModified();
        for (int i = 0; i < 10; ++i) {
            QSaveFile save(document);
            QVERIFY(save.open(QIODevice::WriteOnly));
            const auto body = "atomchange" + QByteArray::number(i);
            QCOMPARE(save.write(body), body.size());
            QVERIFY(save.commit());
            QFile file(document);
            QVERIFY(file.open(QIODevice::ReadWrite));
            QVERIFY(file.setFileTime(original_time, QFileDevice::FileModificationTime));
            QTest::qWait(35);
        }
        QTRY_COMPARE_WITH_TIMEOUT(text("atomchange9").size(), 1, 6000);
        QVERIFY(text("atomchange1").isEmpty());
        QVERIFY(write_file(document, "finalchange"));
        QTRY_COMPARE_WITH_TIMEOUT(text("finalchange").size(), 1, 6000);
        QVERIFY(text("hiddencontent").isEmpty() && text("outsidecontent").isEmpty());
        QVERIFY(search_files(files, "hidden").isEmpty() && search_files(files, "outside").isEmpty());
        QCOMPARE(files.sources().front().completed, completed);
    }

    void deleting_a_sibling_does_not_index_an_unfinished_replacement() {
        QTemporaryDir directory(QDir::current().filePath("watch-interleaved-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        const auto document = root + "/report.txt";
        const auto sibling = root + "/sibling.txt";
        QVERIFY(write_file(document, "original 000"));
        QVERIFY(write_file(sibling, "unrelated"));
        const auto date = QFileInfo(document).lastModified();
        FileManager files(directory.filePath("profile"));
        content_settings selected{true, {root}};
        selected.features.photos = selected.features.video = false;
        files.configure(file_search_mode::selected, {root}, {}, selected);
        const auto text = [&](const QString &phrase) {
            return search_files(files, phrase, file_search_target::documents);
        };
        QTRY_COMPARE_WITH_TIMEOUT(files.analysis_progress().ready, 2, 10000);
        QSignalSpy updates(&files, &FileManager::index_refreshed);
        // The deletion starts a background pass while the report keeps changing.
        // Its size and modification time alone cannot identify the accepted version.
        for (int i = 0; i < 10; ++i) {
            QSaveFile save(document);
            QVERIFY(save.open(QIODevice::WriteOnly));
            const auto body = "changing " + QByteArray::number(100 + i);
            QCOMPARE(save.write(body), body.size());
            QVERIFY(save.commit());
            QFile file(document);
            QVERIFY(file.open(QIODevice::ReadWrite));
            QVERIFY(file.setFileTime(date, QFileDevice::FileModificationTime));
            file.close();
            if (i == 1)
                QVERIFY(QFile::remove(sibling));
            QTest::qWait(110);
            QVERIFY(text("changing").isEmpty());
        }
        QVERIFY(!updates.isEmpty());
        QVERIFY(text("original").isEmpty());
        QTRY_COMPARE_WITH_TIMEOUT(text("\"changing 109\"").size(), 1, 6000);
        QVERIFY(text("unrelated").isEmpty());

        selected.manual = true;
        files.configure(file_search_mode::selected, {root}, {}, selected);
        QTRY_VERIFY(!files.indexing_names());
        QVERIFY(files.content_paused());
        QVERIFY(write_file(document, "manualversion"));
        files.pause_content(false);
        QTRY_VERIFY_WITH_TIMEOUT(files.content_paused(), 6000);
        QCOMPARE(text("manualversion").size(), 1);
        QVERIFY(text("changing").isEmpty());
    }

    void reopening_checks_closed_edits_without_accepting_a_concurrent_save() {
        QTemporaryDir directory(QDir::current().filePath("watch-opening-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        const auto profile = directory.filePath("profile");
        const auto closed = root + "/closed.txt";
        const auto writing = root + "/writing.txt";
        QVERIFY(write_file(closed, "previousrecord"));
        QVERIFY(write_file(writing, "oldrecord"));
        content_settings selected{true, {root}};
        selected.features.photos = selected.features.video = false;
        qint64 completed = 0;
        {
            FileManager files(profile);
            files.configure(file_search_mode::selected, {root}, {}, selected);
            QTRY_COMPARE_WITH_TIMEOUT(files.analysis_progress().ready, 2, 10000);
            completed = files.sources().front().completed;
        }
        QVERIFY(write_file(closed, "closededit"));
        QVERIFY(write_file(writing, "unfinished 0"));
        FileManager files(profile);
        files.configure(file_search_mode::selected, {root}, {}, selected);
        const auto text = [&](const QString &phrase) {
            return search_files(files, phrase, file_search_target::documents);
        };
        for (int i = 1; i <= 12; ++i) {
            QTest::qWait(100);
            QVERIFY(text("unfinished").isEmpty());
            QVERIFY(write_file(writing, "unfinished " + QByteArray::number(i)));
        }
        QTRY_COMPARE_WITH_TIMEOUT(text("closededit").size(), 1, 6000);
        QVERIFY(text("previousrecord").isEmpty());
        QVERIFY(write_file(writing, "finishedrecord"));
        QTRY_COMPARE_WITH_TIMEOUT(text("finishedrecord").size(), 1, 6000);
        QVERIFY(text("unfinished").isEmpty());
        QCOMPARE(files.sources().front().completed, completed);
    }

    void watches_rejected_replacements_and_unavailable_saved_links() {
        QTemporaryDir directory(QDir::current().filePath("rejected-watch-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        const auto path = root + "/draft.txt";
        const auto saved = root + "/saved.txt";
        QVERIFY(write_file(path) && write_file(saved));
        FileManager files(directory.filePath("profile"), {saved});
        files.configure(file_search_mode::selected, {root});
        QTRY_VERIFY(!files.indexing_names());
        QCOMPARE(search_files(files).size(), 2);
        // Establish that live monitoring is active, independently of the startup scan.
        QVERIFY(write_file(root + "/start.txt"));
        QTRY_COMPARE_WITH_TIMEOUT(search_files(files).size(), 3, 5000);
        QSignalSpy updates(&files, &FileManager::index_refreshed);
        QVERIFY(write_file(path, "MZ renamed executable"));
        QTRY_VERIFY_WITH_TIMEOUT(!updates.isEmpty(), 5000);
        QVERIFY(search_files(files, "draft").isEmpty());
        updates.clear();
        QVERIFY(write_file(path, "a usable file again"));
        QTRY_VERIFY_WITH_TIMEOUT(!updates.isEmpty(), 5000);
        QCOMPARE(search_files(files, "draft").size(), 1);
        updates.clear();
        QVERIFY(QFile::remove(saved));
        QTRY_VERIFY_WITH_TIMEOUT(!updates.isEmpty(), 5000);
        const auto matches = search_files(files, "saved");
        QCOMPARE(matches.size(), 1);
        QVERIFY(matches.front().saved && !matches.front().available);
        QCOMPARE(saved_files(files).size(), 1);
    }

    void replacing_a_subfolder_with_a_file_does_not_keep_refreshing_recents() {
        QTemporaryDir directory(QDir::current().filePath("changed-kind-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        const auto target = root + "/report.txt";
        QVERIFY(write_file(target + "/old.txt"));
        FileManager files(directory.filePath("profile"));
        files.configure(file_search_mode::selected, {root});
        QTRY_VERIFY(!files.indexing_names());
        QCOMPARE(search_files(files).size(), 1);
        QVERIFY(QDir().rename(target, directory.filePath("moved")));
        QVERIFY(write_file(target));
        const auto recent = [&] { return search_files(files, {}, file_search_target::recent); };
        QTRY_COMPARE_WITH_TIMEOUT(recent().value(0).name, QString("report.txt"), 5000);
        files.set_recent_filter({}, QDateTime::currentMSecsSinceEpoch());
        QVERIFY(write_file(root + "/arrival.txt"));
        QTRY_COMPARE_WITH_TIMEOUT(recent().value(0).name, QString("arrival.txt"), 5000);
        QVERIFY(write_file(root + "/another.txt"));
        QTRY_COMPARE_WITH_TIMEOUT(recent().value(0).name, QString("another.txt"), 5000);
        QCOMPARE(recent().size(), 2);
    }

    void busy_writes_refresh_recents_only_after_a_quiet_period() {
        QTemporaryDir directory(QDir::current().filePath("busy-writes-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("packed");
        const auto count = qEnvironmentVariableIsSet("FORADECK_TEST_LARGE_WATCH") ? 10000 : 180;
        for (int i = 0; i < count; ++i)
            QVERIFY(write_file(root + QString("/unchanged-%1.txt").arg(i)));
        FileManager files(directory.filePath("profile"));
        files.configure(file_search_mode::selected, {root});
        QTRY_VERIFY_WITH_TIMEOUT(!files.indexing_names(), 30000);
        QSignalSpy updates(&files, &FileManager::index_refreshed);
        // A newly arrived file must remain observable even after hitting the watch budget.
        const auto path = root + "/Stream.txt";
        QVERIFY(write_file(path));
        QTRY_VERIFY_WITH_TIMEOUT(!updates.isEmpty(), 15000);
        const auto recent = [&] { return search_files(files, {}, file_search_target::recent, {}, 1); };
        const auto first = recent().value(0);
        QCOMPARE(first.name, QString("Stream.txt"));
        files.set_recent_filter({}, QDateTime::currentMSecsSinceEpoch());
        updates.clear();
        const auto start = std::clock();
        QFile writer(path);
        QVERIFY(writer.open(QIODevice::Append));
        for (int i = 0; i < 16; ++i) {
            QCOMPARE(writer.write("updated"), 7);
            QVERIFY(writer.flush());
            QTest::qWait(75);
        }
        QVERIFY(updates.isEmpty());
        QVERIFY(recent().isEmpty());
        writer.close();
        QTRY_VERIFY_WITH_TIMEOUT(!updates.isEmpty(), 10000);
        if (qEnvironmentVariableIsSet("FORADECK_TEST_LARGE_WATCH"))
            qInfo("16 appends in directory of %d files used %.1f ms of CPU", count,
                  (std::clock() - start) * 1000.0 / CLOCKS_PER_SEC);
        const auto edited = recent().value(0);
        QCOMPARE(edited.name, first.name);
        QCOMPARE(edited.added, first.added);
        QCOMPARE(edited.size, first.size + 16 * 7);
        QCOMPARE(updates.size(), 1);
    }

    void follows_new_files_in_a_large_tree() {
        QTemporaryDir directory(QDir::current().filePath("many-files-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        const auto count = qEnvironmentVariableIsSet("FORADECK_TEST_LARGE_WATCH") ? 10000 : 160;
        for (int i = 0; i < count; ++i)
            QVERIFY(write_file(root + QString("/dir-%1/entry-%2.txt").arg(i % 20).arg(i)));
        FileManager files(directory.filePath("profile"));
        files.configure(file_search_mode::selected, {root});
        QTRY_VERIFY_WITH_TIMEOUT(!files.indexing_names(), 30000);
        const auto completed = files.sources().front().completed;
        const auto target = root + "/dir-1/latest.pdf";
        QVERIFY(write_file(target + ".crdownload"));
        QVERIFY(QFile::rename(target + ".crdownload", target));
        QVERIFY(write_file(root + "/dir-2/sub/new.png"));
        QTRY_COMPARE_WITH_TIMEOUT(search_files(files, "*.pdf").value(0).name, QString("latest.pdf"), 10000);
        QTRY_COMPARE_WITH_TIMEOUT(search_files(files, "*.png").value(0).name, QString("new.png"), 10000);
        QCOMPARE(files.sources().front().completed, completed);
    }

    void reconciles_changes_missed_while_closed() {
        QTemporaryDir directory(QDir::current().filePath("missed-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto profile = directory.filePath("profile");
        const auto root = directory.filePath("chosen");
        QVERIFY(write_file(root + "/already.txt"));
        qint64 completed = 0;
        {
            FileManager files(profile);
            files.configure(file_search_mode::selected, {root});
            QTRY_VERIFY(!files.indexing_names());
            QCOMPARE(search_files(files).size(), 1);
            completed = files.sources().front().completed;
        }
        QVERIFY(write_file(root + "/new/subfolder/fresh.txt"));
        FileManager reopened(profile);
        reopened.configure(file_search_mode::selected, {root});
        QTRY_COMPARE_WITH_TIMEOUT(search_files(reopened).size(), 2, 5000);
        QCOMPARE(reopened.sources().front().completed, completed);
        QCOMPARE(search_files(reopened, "fresh").value(0).name, QString("fresh.txt"));
    }

    void recent_files_use_discovery_edit_and_open_times_and_respect_privacy() {
        QTemporaryDir directory(QDir::current().filePath("recent-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        const auto image = root + "/private/capture.png";
        const auto invoice = root + "/private-other/invoice.pdf";
        const auto export_path = root + "/report.csv";
        const auto make_old = [&](const QString &path, int days) {
            QFile file(path);
            return write_file(path) && file.open(QIODevice::ReadWrite) &&
                   file.setFileTime(QDateTime::currentDateTime().addDays(-days), QFileDevice::FileModificationTime);
        };
        QVERIFY(make_old(image, 1));
        QVERIFY(make_old(invoice, 2));
        QVERIFY(make_old(export_path, 3));
        FileManager files(directory.filePath("profile"));
        files.configure(file_search_mode::selected, {root});
        QTRY_VERIFY(!files.indexing_names());
        const auto recent = [&](const QHash<QString, usage_record> &usage = {}, int limit = 3) {
            return search_files(files, {}, file_search_target::recent, usage, limit);
        };
        QCOMPARE(recent().size(), 3);
        QCOMPARE(recent().first().name, QString("capture.png"));
        const QHash<QString, usage_record> opened{
            {FileManager::saved_path_identity(export_path), {1, QDateTime::currentSecsSinceEpoch()}}};
        QCOMPARE(recent(opened).first().name, QString("report.csv"));
        files.set_recent_filter({root + "/private"}, 0);
        QCOMPARE(recent().size(), 2);
        QCOMPARE(recent({}, 1).first().name, QString("invoice.pdf"));
        QCOMPARE(search_files(files, "capture").size(), 1);
        files.set_recent_filter({root + "/private"}, QDateTime::currentMSecsSinceEpoch());
        QVERIFY(recent(opened).isEmpty());
        const auto download = root + "/download.pdf";
        QVERIFY(make_old(download, 300));
        QTRY_COMPARE_WITH_TIMEOUT(recent().value(0).name, QString("download.pdf"), 5000);
        QCOMPARE(recent().size(), 1);
        QVERIFY(QFile::remove(download));
        QVERIFY(recent().isEmpty());
        files.set_recent_filter({}, 0);
        QCOMPARE(recent().size(), 3);
        QVERIFY(QFileInfo::exists(image));
    }

    void recent_skips_automatic_matches_under_hidden_directories() {
        QTemporaryDir directory(QDir::current().filePath("hidden-recent-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        const auto hidden = root + "/.cache/temp/new.txt";
        const auto shown = root + "/cache/visible.txt";
        QVERIFY(write_file(shown));
        QVERIFY(write_file(hidden));
        FileManager files(directory.filePath("profile"));
        files.configure(file_search_mode::selected, {root});
        QTRY_VERIFY(!files.indexing_names());
        const QHash<QString, usage_record> history{
            {FileManager::saved_path_identity(hidden), {1, QDateTime::currentSecsSinceEpoch() + 10}}};
        const auto recent = [&] { return search_files(files, {}, file_search_target::recent, history, 1); };
        QCOMPARE(recent().value(0).name, QString("visible.txt"));
        QCOMPARE(search_files(files, "new").value(0).name, QString("new.txt"));
        files.set_saved(hidden, true);
        QTRY_COMPARE(recent().value(0).name, QString("new.txt"));
        files.set_recent_filter({root + "/.cache"}, 0);
        QCOMPARE(recent().value(0).name, QString("visible.txt"));
    }

    void queued_results_cannot_bypass_new_privacy_settings() {
        QTemporaryDir directory(QDir::current().filePath("queued-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        QVERIFY(write_file(root + "/secret.txt"));
        FileManager files(directory.filePath("profile"));
        files.configure(file_search_mode::selected, {root});
        QTRY_VERIFY(!files.indexing_names());
        QCOMPARE(search_files(files, {}, file_search_target::recent).size(), 1);
        for (auto target : {file_search_target::recent, file_search_target::names}) {
            QObject receiver;
            std::optional<QVector<file_match>> reply;
            files.search(
                {}, 1, &receiver, [&](quint64, QVector<file_match> rows) { reply = std::move(rows); },
                std::make_shared<std::atomic<quint64>>(1), {}, {}, false, 10, 0, target);
            // Hold the receiver's event loop until the worker has queued its result.
            const auto workers = receiver.findChildren<QFutureWatcherBase *>();
            QCOMPARE(workers.size(), 1);
            workers.first()->waitForFinished();
            QVERIFY(!reply.has_value());
            if (target == file_search_target::recent)
                files.set_recent_filter({root}, 0);
            else
                files.configure(file_search_mode::selected, {root}, {root});
            QTRY_VERIFY(reply.has_value());
            QVERIFY(reply->isEmpty());
        }
    }

#ifndef Q_OS_WIN
    void detached_root_reappears_after_an_untrusted_link() {
        QTemporaryDir directory(QDir::current().filePath("watch-detached-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        const auto target = directory.filePath("outside");
        QVERIFY(write_file(root + "/documents/first.txt"));
        QVERIFY(write_file(target + "/documents/hidden.txt"));
        FileManager files(directory.filePath("profile"));
        files.configure(file_search_mode::selected, {root});
        QTRY_VERIFY(!files.indexing_names());
        QVERIFY(write_file(root + "/ready.txt"));
        QTRY_COMPARE_WITH_TIMEOUT(search_files(files).size(), 2, 6000);
        QSignalSpy updates(&files, &FileManager::index_refreshed);
        QVERIFY(QDir().rename(root, directory.filePath("moved")));
        QVERIFY(QFile::link(target, root));
        QTRY_VERIFY_WITH_TIMEOUT(!updates.isEmpty(), 6000);
        QVERIFY(search_files(files, "hidden").isEmpty());
        QVERIFY(search_files(files, {}, file_search_target::recent).isEmpty());
        QVERIFY(QFile::remove(root));
        QVERIFY(write_file(root + "/documents/fresh.txt"));
        QTRY_COMPARE_WITH_TIMEOUT(search_files(files, "fresh").size(), 1, 8000);
        QVERIFY(write_file(root + "/documents/later.txt"));
        QTRY_COMPARE_WITH_TIMEOUT(search_files(files, "later").size(), 1, 6000);
        QCOMPARE(search_files(files).size(), 2);
    }

    void replaced_exclusion_protects_the_original_path_and_the_link_target() {
        QTemporaryDir directory(QDir::current().filePath("excluded-alias-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        const auto blocked = root + "/private";
        const auto target = root + "/target";
        QVERIFY(write_file(target + "/secret.txt"));
        QVERIFY(QFile::link(target, blocked));
        FileManager files(directory.filePath("profile"));
        files.configure(file_search_mode::selected, {root}, {blocked}, {true, {root}});
        QTRY_VERIFY(!files.indexing_names());
        QVERIFY(search_files(files).isEmpty());
        QVERIFY(QFile::remove(blocked));
        QVERIFY(write_file(blocked + "/hidden.txt"));
        QVERIFY(write_file(root + "/visible.txt"));
        QTRY_COMPARE_WITH_TIMEOUT(search_files(files, "visible").size(), 1, 5000);
        QVERIFY(!files.analysis_scope().allows(blocked + "/hidden.txt"));
        QVERIFY(!files.analysis_scope().allows(target + "/secret.txt"));
        QCOMPARE(search_files(files).size(), 1);
        QCOMPARE(search_files(files, {}, file_search_target::recent).size(), 1);
    }

    void hiding_a_folder_alias_also_hides_its_target_from_recent_files() {
        QTemporaryDir directory(QDir::current().filePath("hidden-alias-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        const auto alias = directory.filePath("alias");
        QVERIFY(write_file(root + "/secret.txt"));
        QVERIFY(QFile::link(root, alias));
        FileManager files(directory.filePath("profile"));
        files.configure(file_search_mode::selected, {root});
        QTRY_VERIFY(!files.indexing_names());
        files.set_recent_filter({alias}, 0);
        QVERIFY(search_files(files, {}, file_search_target::recent).isEmpty());
        QCOMPARE(search_files(files, "secret").size(), 1);
    }
#endif

    void date_queries_apply_to_names_text_media_and_cached_previews() {
        QTemporaryDir directory(QDir::current().filePath("dates-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        const auto manual = root + "/manual.txt";
        const auto photo = root + "/123.png";
        const auto second = root + "/second.txt";
        const auto yesterday = QDateTime(QDate::currentDate().addDays(-1), QTime(12, 0));
        for (const auto &path : {manual, photo}) {
            QVERIFY(write_file(path, "unexpected outage"));
            QFile file(path);
            QVERIFY(file.open(QIODevice::ReadWrite));
            QVERIFY(file.setFileTime(yesterday, QFileDevice::FileModificationTime));
        }
        QVERIFY(write_file(second, "unexpected outage"));
        FileManager files(directory.filePath("profile"));
        files.configure(file_search_mode::off, {}, {}, {true, {}, false, {}, true});
        files.configure(file_search_mode::selected, {root}, {}, {true, {root}});
        QVERIFY(files.content_available());
        QTRY_COMPARE_WITH_TIMEOUT(files.analysis_progress().ready, 2, 10000);
        const auto history =
            QHash<QString, usage_record>{{FileManager::saved_path_identity(second), {1, yesterday.toSecsSinceEpoch()}}};
        const auto query = [&](const QString &text, file_search_target target = file_search_target::names) {
            return search_files(files, text, target, history);
        };
        const auto names = query("");
        QCOMPARE(names.size(), 3);
        QCOMPARE(query("вчера txt").value(0).name, QString("manual.txt"));
        QCOMPARE(query("скриншоты вчера").value(0).name, QString("123.png"));
        QCOMPARE(query("изменённые вчера *.txt").value(0).name, QString("manual.txt"));
        QCOMPARE(query("открывал вчера txt").value(0).name, QString("second.txt"));
        QCOMPARE(query("добавленные за 20 минут txt").size(), 2);
        QCOMPARE(query("вчера txt outage", file_search_target::content).value(0).name, QString("manual.txt"));
        const auto hits = query("outage opened yesterday .txt", file_search_target::everywhere);
        QCOMPARE(hits.size(), 1);
        QCOMPARE(hits.first().name, QString("second.txt"));
        QCOMPARE(hits.first().phrase, QString("outage"));
        QVERIFY(hits.first().by_content());
        QCOMPARE(FileManager::filter_matches("opened yesterday *.txt", names).value(0).name, QString("second.txt"));
        QCOMPARE(FileManager::filter_matches("photo yesterday", names).value(0).name, QString("123.png"));
        QCOMPARE(FileManager::filter_matches("добавлено вчера", names).size(), 0);
    }

    void dates_keep_quoted_text_and_filename_masks_intact() {
        QTemporaryDir directory(QDir::current().filePath("dated-quotes-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        const auto one = root + "/PDF report-12.txt";
        const auto two = root + "/PDF report-13.txt";
        const auto third = root + "/photo sample-24.txt";
        const auto yesterday = QDateTime(QDate::currentDate().addDays(-1), QTime(12, 0));
        QVERIFY(write_file(one, "Order #452. Заказ #452. Close? Verify*. Смета за 20 минут."));
        QVERIFY(write_file(two, "Order 452. Заказ 452. Close. Verify."));
        QVERIFY(write_file(third, "Order #452. Заказ #452."));
        for (const auto &path : {one, two, third}) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::ReadWrite));
            QVERIFY(file.setFileTime(yesterday, QFileDevice::FileModificationTime));
        }
        FileManager files(directory.filePath("profile"));
        files.configure(file_search_mode::selected, {root}, {}, {true, {root}});
        QTRY_COMPARE_WITH_TIMEOUT(files.analysis_progress().ready, 3, 10000);
        files.update_metadata(one, {"work", "wo\"rk"}, false);
        files.update_metadata(two, {"work"}, false);
        files.update_metadata(third, {"draft"}, false);
        file_collection rule;
        rule.target = file_search_target::documents;
        rule.extensions.insert("txt");
        const auto saved = file_collection::parse(rule.serialize());
        for (const auto &query :
             {"TXT yesterday \"Order #452\" #work", "txt вчера \"Заказ #452\" -#draft", "\"Close?\" вчера txt",
              "\"Verify*\" yesterday txt", "вчера \"Смета за 20 минут\" .txt", "#wo\"rk вчера \"Order #452\" txt"}) {
            const auto results = search_files(files, query, saved.target, {}, 30, saved);
            QCOMPARE(results.size(), 1);
            QCOMPARE(results.first().path, FileManager::saved_path_identity(one));
            QVERIFY(results.first().by_content());
        }
        QCOMPARE(FileManager::content_phrase("TXT yesterday \"Order #452\" #work"), QString("\"Order #452\""));
        QCOMPARE(search_files(files, "\"Order #452\"", file_search_target::content).size(), 2);
        QCOMPARE(search_files(files, "\"Order 452\"", file_search_target::content).value(0).name, "PDF report-13.txt");
        const auto names = search_files(files);
        const QList<QPair<QString, qsizetype>> masks{
            {"PDF report-??.txt", 2}, {"photo sample-??.txt", 1}, {"*.txt #work", 2}, {"#wo\"rk *.txt", 1}};
        for (const auto &[mask, expected] : masks) {
            const auto dated = QStringLiteral("вчера ") + mask;
            QCOMPARE(search_files(files, mask).size(), expected);
            QCOMPARE(search_files(files, dated).size(), expected);
            QCOMPARE(search_files(files, dated, saved.target).size(), expected);
            QCOMPARE(FileManager::filter_matches(dated, names).size(), expected);
        }
    }

    void explicit_sources_also_apply_to_masks_periods_tags_and_empty_rules() {
        QTemporaryDir directory(QDir::current().filePath("source-filters-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        const auto path = root + "/report.txt";
        const auto outside = directory.filePath("other/document.txt");
        QVERIFY(write_file(path, "text layer"));
        QVERIFY(write_file(outside, "unapproved"));
        QVERIFY(write_file(root + "/capture.png"));
        FileManager files(directory.filePath("profile"));
        files.configure(file_search_mode::selected, {root, QFileInfo(outside).absolutePath()}, {}, {true, {root}});
        QTRY_COMPARE_WITH_TIMEOUT(files.analysis_progress().ready, 1, 10000);
        files.update_metadata(path, {"tag"}, false);
        QTRY_COMPARE(search_files(files, "#tag").size(), 1);
        QCOMPARE(search_files(files, "*.txt", file_search_target::everywhere).size(), 2);
        for (const auto &query : QStringList{"", "today", "*.txt", "r*.txt", ".txt", "#tag"}) {
            QVERIFY(search_files(files, query, file_search_target::ocr).isEmpty());
            QVERIFY(search_files(files, query, file_search_target::speech).isEmpty());
            const auto results = search_files(files, query, file_search_target::documents);
            QCOMPARE(results.size(), 1);
            QCOMPARE(results.first().name, QString("report.txt"));
        }
        QVERIFY(search_files(files, "d*.txt", file_search_target::documents).isEmpty());
        files.configure(file_search_mode::selected, {root}, {}, {false, {root}});
        QTRY_VERIFY(!files.indexing_names());
        QVERIFY(search_files(files, "today", file_search_target::documents).isEmpty());
    }

    void file_type_with_date_does_not_require_a_document_decoder() {
        QTemporaryDir directory(QDir::current().filePath("document-date-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        for (const auto &suffix : {"pdf", "docx", "xlsb", "pages", "png"})
            QVERIFY(write_file(root + "/report." + suffix));
        FileManager files(directory.filePath("profile"));
        files.configure(file_search_mode::selected, {root}, {}, {false});
        QTRY_VERIFY(!files.indexing_names());
        const auto results = search_files(files, "документы сегодня");
        QCOMPARE(results.size(), 4);
        QCOMPARE(FileManager::filter_matches("documents today", search_files(files)).size(), 4);
    }

    void recent_refills_after_unavailable_saved_files_before_applying_a_small_limit() {
        QTemporaryDir directory(QDir::current().filePath("refill-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        const auto first = root + "/first.txt";
        const auto second = root + "/second.txt";
        const auto outside = directory.filePath("not-selected.txt");
        QVERIFY(write_file(first) && write_file(second) && write_file(outside));
        QStringList saved{first, second, outside};
        const auto now = QDateTime::currentSecsSinceEpoch();
        QHash<QString, usage_record> history{{FileManager::saved_path_identity(first), {1, now + 2}},
                                             {FileManager::saved_path_identity(second), {1, now + 1}},
                                             {FileManager::saved_path_identity(outside), {1, now + 3}}};
        for (int i = 0; i < 80; ++i) {
            const auto gone = root + QString("/unavailable-%1.txt").arg(i);
            saved.append(gone);
            history.insert(FileManager::saved_path_identity(gone), {1, now + i + 4});
        }
        std::atomic_int inspected{0};
        FileManager files(directory.filePath("profile"), saved);
        files.configure(file_search_mode::selected, {root});
        QTRY_VERIFY(!files.indexing_names());
        FileManagerFixture::inspect(files, [&](const QString &) { ++inspected; });
        const auto result = search_files(files, {}, file_search_target::recent, history, 1);
        QCOMPARE(inspected.load(), saved.size());
        QCOMPARE(result.size(), 1);
        QCOMPARE(result.front().name, QString("first.txt"));
    }

    void file_search_applies_display_order_after_selecting_matches() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto first = temporary.filePath("report.txt");
        const auto second = temporary.filePath("a-report.txt");
        QVERIFY(write_file(first) && write_file(second));
        FileManager manager(temporary.filePath("profile"), {first, second});
        manager.configure(file_search_mode::selected, {temporary.path()}, {}, {false});
        QTRY_VERIFY(!manager.indexing_names());
        manager.update_metadata(first, {"Alpha", "Fixture"}, false);
        manager.update_metadata(second, {"Zulu", "Fixture"}, true);
        const QHash<QString, usage_record> history{{FileManager::saved_path_identity(second), {1, 200}}};
        const auto search = [&](const QString &query, int limit, int mode) {
            return wait_for_result<QVector<file_match>>([&](QObject *receiver, auto completed) {
                manager.search(
                    query, 1, receiver,
                    [completed](quint64, QVector<file_match> matches) { completed(std::move(matches)); },
                    std::make_shared<std::atomic<quint64>>(1), history, {"Fixture"}, false, limit, mode);
            });
        };
        // Relevance still selects the bounded subset, even when display order would put a-report first.
        const auto limited = search("report", 1, 1);
        QCOMPARE(limited.size(), 1);
        QCOMPARE(limited.first().name, QString("report.txt"));
        for (const int mode : {1, 2, 3}) {
            const auto entries = search("report", 2, mode);
            QCOMPARE(entries.size(), 2);
            QCOMPARE(entries.first().name, QString("a-report.txt"));
        }
        const auto by_tag = search("*report*", 2, 4);
        QCOMPARE(by_tag.size(), 2);
        QCOMPARE(by_tag.first().name, QString("report.txt"));
    }

    void search_honors_large_limit_and_refills_after_rejected_files() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        QStringList paths;
        for (int index = 0; index < 240; ++index) {
            const auto path = temporary.filePath(QString("draft-%1.txt").arg(index, 3, 10, QLatin1Char('0')));
            QVERIFY(write_file(path, index < 10 ? QByteArray("MZ") : QByteArray("notes")));
            paths.append(path);
        }
        FileManager manager(temporary.filePath("profile"), paths);
        manager.configure(file_search_mode::selected, {temporary.path()}, {}, {false});
        QTRY_VERIFY(!manager.indexing_names());
        for (const auto &path : paths)
            manager.update_metadata(path, {}, true);
        const auto entries = wait_for_result<QVector<file_match>>([&](QObject *receiver, auto completed) {
            manager.search(
                {}, 1, receiver, [completed](quint64, QVector<file_match> matches) { completed(std::move(matches)); },
                std::make_shared<std::atomic<quint64>>(1), {}, {}, true, 225, 1);
        });
        QCOMPARE(entries.size(), 225);
        QCOMPARE(entries.first().name, QString("draft-010.txt"));
        QCOMPARE(entries.last().name, QString("draft-234.txt"));
    }

    void filename_queries_data() {
        QTest::addColumn<QString>("query");
        QTest::addColumn<QStringList>("expected");
        QTest::newRow("extension-and-tag") << ".pdf #WORK -#archive" << QStringList{"Report[4].PDF"};
        QTest::newRow("literal-brackets-in-mask") << "report[?].pdf #work" << QStringList{"Report[4].PDF"};
        QTest::newRow("single-character-mask") << "memo-??.txt" << QStringList{"memo-12.txt"};
        QTest::newRow("extension-with-name") << "memo.txt" << QStringList{"memo-12.txt", "memo-123.txt"};
        QTest::newRow("unknown-tag") << "*.pdf #missing" << QStringList{};
        QTest::newRow("unknown-exclusion") << "*.pdf -#missing" << QStringList{"Report[4].PDF", "Report4.pdf"};
    }

    void filename_queries() {
        QFETCH(QString, query);
        QFETCH(QStringList, expected);
        QVector<file_match> files;
        for (const QString &name :
             QStringList{"Report[4].PDF", "Report4.pdf", "memo-12.txt", "memo-123.txt", "memo.docx"}) {
            file_match entry;
            entry.name = name;
            entry.tags = {"work"};
            if (name == "Report4.pdf")
                entry.tags.append("Archive");
            files.append(entry);
        }
        QStringList names;
        for (const auto &match : FileManager::filter_matches(query, files))
            names.append(match.name);
        QCOMPARE(names, expected);
    }

    void tag_renaming_merges_equivalent_names_and_preserves_other_files() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto first = temporary.filePath("one.txt");
        const auto second = temporary.filePath("two.txt");
        FileManager manager(temporary.filePath("profile"));
        manager.update_metadata(first, {"Work", "Review"}, true);
        manager.update_metadata(second, {"WORK", "Final"}, false);
        manager.rename_tag("work", "Review");
        QCOMPARE(manager.tags_for(first), QStringList{"Review"});
        QCOMPARE(manager.tags_for(second), (QStringList{"Final", "Review"}));
        QCOMPARE(manager.tag_names(), (QStringList{"Final", "Review"}));
        manager.update_metadata(first, {"invalid tag"}, false);
        QCOMPARE(manager.tags_for(first), QStringList{"Review"});
        QVERIFY(manager.is_favorite(first));
        manager.rename_tag("review", {});
        QVERIFY(manager.tags_for(first).isEmpty());
        QVERIFY(manager.is_favorite(first));
        QCOMPARE(manager.tags_for(second), QStringList{"Final"});
    }

    void restoring_metadata_sanitizes_tags_and_ignores_relative_paths() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto path = temporary.filePath("draft.txt");
        const auto previous = temporary.filePath("previous.txt");
        FileManager manager(temporary.filePath("profile"));
        manager.update_metadata(previous, {"old"}, true);
        const QVariantMap properties{{"tags", QStringList{"Work", "work", "bad tag", "Final"}}, {"favorite", true}};
        manager.restore_metadata({{path, properties}, {"relative.md", properties}});
        QCOMPARE(manager.metadata_values().size(), 1);
        QCOMPARE(manager.tags_for(path), (QStringList{"Work", "Final"}));
        QVERIFY(manager.is_favorite(path));
        QVERIFY(manager.tags_for(previous).isEmpty());
        QVERIFY(!manager.is_favorite(previous));
    }

    void old_index_recovers_added_dates_only_for_immediate_children() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto folder = temporary.filePath("records_10%");
        QVERIFY(QDir().mkpath(folder));
        const auto path = QDir(folder).filePath("draft.txt");
        const auto nested = QDir(folder).filePath("sub/draft.txt");
        const auto neighbor = temporary.filePath("recordsX10x/sibling.txt");
        {
            // This was the persisted file index before first-seen timestamps were introduced.
            sqlite3 *raw = nullptr;
            QCOMPARE(sqlite3_open(temporary.filePath("file-index.sqlite").toUtf8().constData(), &raw), SQLITE_OK);
            std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
            foradeck::sqlite_execute(raw, "CREATE TABLE files(path TEXT PRIMARY KEY,name TEXT NOT NULL,"
                                          "scope TEXT NOT NULL,seen INTEGER NOT NULL)");
            for (const auto &entry : {path, nested, neighbor}) {
                auto key = entry;
#ifdef Q_OS_WIN
                key = key.toCaseFolded();
#endif
                foradeck::SqliteStatement insert(raw, "INSERT INTO files VALUES(?,?,'old',1234567)");
                insert.bind(1, key);
                insert.bind(2, QFileInfo(entry).fileName());
                insert.next();
            }
        }
        FileManager manager(temporary.path());
        const auto dates = directory_dates(manager, folder);
        QCOMPARE(dates.size(), 1);
        QCOMPARE(QFileInfo(dates.constBegin().key()).fileName(), QString("draft.txt"));
        QCOMPARE(dates.constBegin().value(), qint64(1234567));
        QCOMPARE(directory_dates(manager, path), dates);
        const auto read_dates = manager.directory_date_reader();
        int polls = 0;
        QVERIFY(read_dates({path, nested, neighbor}, [&] { return ++polls >= 3; }).isEmpty());
        QCOMPARE(polls, 3);
        QCOMPARE(read_dates({path}, {}), dates);
        QVERIFY(write_file(path));
        manager.set_saved(path, true);
        QTRY_VERIFY(!manager.is_saving());
        QCOMPARE(directory_dates(manager, folder), dates);
    }
};

QTEST_GUILESS_MAIN(FileManagerTest)
#include "file_manager_test.moc"
