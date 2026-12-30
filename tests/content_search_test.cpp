#include <functional>
#include <numeric>
#include <QBuffer>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPointer>
#include <QTemporaryDir>
#include <QtTest>
#include <utility>

#include "content_search_fixture.h"
#include "ContentIndex.h"
#include "ContentModels.h"
#include "ContentQueue.h"
#include "ContentWorker.h"
#include "file_manager_fixture.h"
#include "FileManager.h"
#include "SqliteHelpers.h"

namespace {

QVector<float> unit_vector() {
    QVector<float> result(ContentWorker::dimensions);
    result[0] = 1;
    return result;
}

class ModelReply final : public QNetworkReply {
public:
    ModelReply(const QNetworkRequest &request, QObject *parent) : QNetworkReply(parent) {
        setRequest(request);
        setUrl(request.url());
        open(ReadOnly);
    }

    void respond(const QByteArray &body, NetworkError error = NoError, const QUrl &destination = {},
                 const QByteArray &range = {}) {
        if (!destination.isEmpty())
            setUrl(destination);
        setAttribute(QNetworkRequest::HttpStatusCodeAttribute, range.isEmpty() ? 200 : 206);
        if (!range.isEmpty()) {
            setRawHeader("Content-Range", range);
            setRawHeader("ETag", "\"model-b\"");
        }
        if (error == NoError)
            setRawHeader("Content-Length", QByteArray::number(body.size()));
        response.setData(body);
        response.open(ReadOnly);
        emit readyRead();
        if (!isFinished())
            complete(error);
    }

    void abort() override { complete(OperationCanceledError); }
    qint64 bytesAvailable() const override { return response.bytesAvailable() + QNetworkReply::bytesAvailable(); }

private:
    void complete(NetworkError error) {
        if (error != NoError)
            setError(error, "transfer interrupted");
        setFinished(true);
        emit finished();
    }
    qint64 readData(char *data, qint64 length) override { return response.read(data, length); }
    QBuffer response;
};

class ModelNetwork final : public QNetworkAccessManager {
public:
    int requests = 0;
    QPointer<ModelReply> reply;
    bool pending(const QString &name) const { return reply && reply->isRunning() && reply->url().fileName() == name; }

private:
    QNetworkReply *createRequest(Operation, const QNetworkRequest &request, QIODevice *) override {
        ++requests;
        reply = new ModelReply(request, this);
        return reply;
    }
};

model_catalog::pack test_pack(char version) {
    const auto file = [version](const QByteArray &stem) {
        const auto body = stem + '-' + version;
        const auto name = QString::fromLatin1(stem) + ".bin";
        const auto hash = QCryptographicHash::hash(body, QCryptographicHash::Sha256).toHex();
        return model_catalog::artifact{name, name, body.size(), hash, "ONNX"};
    };
    return {model_task::visuals,
            QString("vision-test-") + version,
            "Test model",
            "https://huggingface.co/example/model/resolve/",
            QString(40, QLatin1Char(version)),
            "Apache-2.0",
            "FP32",
            {file("first"), file("last")},
            512 * 1024 * 1024};
}

const auto pack_a = test_pack('a');
const auto pack_b = test_pack('b');

QByteArray model_file(const QString &directory, const QString &name) {
    QFile file(QDir(directory).filePath(name));
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}
}

class ContentSearchTest : public QObject {
    Q_OBJECT
    FileManagerFixture fixture_sources;

    static void configure_models(ContentModels &models, ModelNetwork &network) {
        models.network = &network;
        models.entries = {pack_a, pack_b};
        models.check_engine = [](const auto &, const auto &) { return true; };
        models.inspect_machine = [](const QString &) {
            model_catalog::machine pc;
            pc.architecture = "x86_64";
            pc.instructions = {"SSE2", "AVX", "AVX2"};
            pc.cores = 8;
            pc.threads = 16;
            pc.free_ram = pc.total_ram = pc.free_disk = 16LL * 1024 * 1024 * 1024;
            pc.onnx = true;
            return pc;
        };
    }

    static void install_first_pack(ContentModels &models, ModelNetwork &network) {
        configure_models(models, network);
        models.download(pack_a.id);
        QTRY_VERIFY(network.pending("first.bin"));
        QCOMPARE(network.reply->url().path(), "/example/model/resolve/" + pack_a.revision + "/first.bin");
        network.reply->respond("first-a");
        QTRY_VERIFY(network.pending("last.bin"));
        network.reply->respond("last-a");
        QTRY_VERIFY(!models.busy());
        QVERIFY2(models.error().isEmpty(), qPrintable(models.error()));
        QCOMPARE(models.selected(model_task::visuals), pack_a.id);
    }

private slots:
    void background_limits_do_not_leak_into_foreground_queries() {
        using namespace processing_budget;
        auto budget = std::make_shared<Runtime>();
        allocation current;
        current.parallelism = 2;
        current.batch_percent = 40;
        budget->apply(current);
        {
            Scope heavy(budget);
            ChildProcess child(77);
            QCOMPARE(threads(4), 2);
            QCOMPARE(io_batch(100), 40);
            {
                ChildProcess same(77);
                QCOMPARE(budget->children().size(), 1);
            }
            QVERIFY(budget->children().contains(77));
            budget->prioritize_search();
            QVERIFY(!ready([] { return true; }));
        }
        QCOMPARE(threads(4), 4);
        QCOMPARE(io_batch(100), 100);
        QVERIFY(budget->children().isEmpty());
    }

    void repeated_searches_do_not_starve_content_indexing() {
        using namespace processing_budget;
        auto budget = std::make_shared<Runtime>();
        Scope indexing(budget);
        budget->prioritize_search();
        int checks = 0;
        // Simulate fresh queries during every wait interval. Bound the old failure instead of hanging the suite.
        QVERIFY(ready([&] {
            budget->prioritize_search();
            return ++checks >= 64;
        }));
        QVERIFY(!ready([] { return true; }));
    }

    void arrivals_and_manual_priority_are_coalesced_independently() {
        content_queue::Requests requests;
        for (int i = 0; i < 10; ++i) {
            requests.append({"first", "second"});
            requests.prioritize("second");
        }
        QCOMPARE(requests.take(), QSet<QString>{"second"});
        QCOMPARE(requests.arrivals(), (QSet<QString>{"first", "second"}));
        QVERIFY(requests.take().isEmpty());
        QVERIFY(requests.arrivals().isEmpty());
    }

    void queued_work_survives_restart_and_forgets_only_obsolete_revisions() {
        namespace queue = content_queue;
        sqlite3 *raw = nullptr;
        QCOMPARE(sqlite3_open(":memory:", &raw), SQLITE_OK);
        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database(raw, sqlite3_close);
        foradeck::sqlite_execute(
            raw,
            "ATTACH DATABASE ':memory:' AS catalog;"
            "CREATE TABLE catalog.files(path,scope,volume_device,revision,size,modified);"
            "INSERT INTO catalog.files VALUES('game.mkv','a','local',1,12,100),('notes.txt','a','local',1,12,100)");
        queue::candidate video{"game.mkv", "/", "local", 12, 100, 1, true};
        queue::candidate text{"notes.txt", "/", "local", 12, 100, 1};
        const auto add = [&](bool retry = false) {
            return queue::enqueue(raw, "a", video, queue::task::speech, "voice-v1", 1, retry);
        };
        queue::start(raw, "a");
        QVERIFY(add());
        QVERIFY(!add());
        QVERIFY(queue::enqueue(raw, "a", text, queue::task::document, "doc", 2, false));
        auto promoted = text;
        promoted.path = "later.txt";
        QVERIFY(queue::enqueue(raw, "a", promoted, queue::task::document, "doc", 3, false));
        queue::promote(raw, {promoted.path});
        QCOMPARE(queue::take(raw, false, 1).first().path, promoted.path);
        QCOMPARE(queue::take(raw, false, 8).first().path, text.path);
        QCOMPARE(queue::take(raw, true, 1).first().path, video.path);
        queue::set_state(raw, video.path, queue::state::partial, queue::reason::none, 120000, 240000);
        foradeck::sqlite_execute(raw, "UPDATE catalog.files SET revision=2 WHERE path='notes.txt'");
        queue::start(raw, "a");
        QVERIFY(add());
        {
            foradeck::SqliteStatement jobs(raw, "SELECT path,done FROM jobs");
            QVERIFY(jobs.next());
            QCOMPARE(jobs.qtext(0), video.path);
            QCOMPARE(jobs.number(1), 120000);
            QVERIFY(!jobs.next());
        }
        for (int i = 0; i < 3; ++i)
            queue::set_state(raw, video.path, queue::state::failed, queue::reason::unreadable);
        queue::start(raw, "a");
        QVERIFY(!add());
        QVERIFY(add(true));
        queue::start(raw, "revoked");
        foradeck::SqliteStatement jobs(raw, "SELECT 1 FROM jobs");
        QVERIFY(!jobs.next());
    }

    void clear_retries_sidecars_after_database_removal() {
        const QString database = "profile/files.sqlite";
        const QString base = "profile/content-index.sqlite";
        QHash<QString, qint64> files{{base, 11}, {base + "-wal", 7}, {base + "-shm", 5}, {base + "-journal", 3}};
        bool busy = true;
        const content_index::detail::cache_access cache{
            [&](const QString &path) { return files.value(path, -1); },
            [&](const QString &path) { return !(busy && path.endsWith("-wal")) && files.remove(path); }};
        QCOMPARE(cache.bytes_used(database), 26);
        QVERIFY(!cache.clear(database));
        QCOMPARE(files.size(), 1);
        QVERIFY(files.contains(base + "-wal"));
        QVERIFY(cache.has_files(database));
        QCOMPARE(cache.bytes_used(database), 7);
        busy = false;
        QVERIFY(cache.clear(database));
        QVERIFY(!cache.has_files(database));
        QCOMPARE(cache.bytes_used(database), 0);
        files.insert(base + "-journal", 0);
        QVERIFY(cache.has_files(database));
        QVERIFY(cache.clear(database));
        QVERIFY(files.isEmpty());
    }

    void protected_installation_paths() {
        for (const auto *path :
             {"C:/Windows/Web/Wallpaper/img.jpg", "C:/Windows/WinSxS/component/license.txt",
              "C:/Users/Example/AppData/Local/Programs/Editor/help.pdf", "/usr/local/share/pkg/icon.png",
              "/opt/application/readme.txt", "/etc/service/help.md", "/usr/lib64/package/notes.md",
              "D:/Program Files/Tool/license.txt", "/home/user/.config/editor/cache.png"})
            QVERIFY2(!content_index::supported(path), path);
        QVERIFY(content_index::supported("C:/Users/Example/Documents/Windows/history.txt"));
        QVERIFY(content_index::supported("/home/user/notes/book.md"));
    }

    void content_requires_explicit_scope() {
        QTemporaryDir directory(QDir::current().filePath("content-scope-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("photos");
        const auto path = root + "/04.png";
        const auto elsewhere = directory.filePath("photos-other/04.png");
        QVERIFY(QDir().mkpath(root + "/private"));
        QVERIFY(QDir().mkpath(directory.filePath("photos-other")));
        QImage photo(20, 20, QImage::Format_RGB32);
        photo.fill(Qt::red);
        QVERIFY(photo.save(path));
        QVERIFY(photo.save(elsewhere));
        QVERIFY(photo.save(root + "/private/06.png"));
        FileManager files(directory.filePath("profile"), {elsewhere});
        QVERIFY(!files.analysis_scope().allows(path));
        files.configure(file_search_mode::off, {}, {}, {true, {root}});
        QVERIFY(!files.analysis_scope().allows(path));
        files.configure(file_search_mode::basic, {root}, {});
        QVERIFY(!files.analysis_scope().allows(path));
        files.configure(file_search_mode::basic, {}, {root + "/private"}, {true, {root}});
        QVERIFY(files.analysis_scope().allows(path));
        auto other_volume = files.analysis_scope();
        other_volume.volumes.insert(FileManager::saved_path_identity(root), "another-drive");
        QVERIFY(!other_volume.allows(path));
        QVERIFY(!files.analysis_scope().allows(elsewhere));
        QVERIFY(!files.analysis_scope().allows(root + "/private/06.png"));
        QVERIFY(!QFileInfo::exists(directory.filePath("profile/content-index.sqlite")));
        const auto key = files.analysis_scope().key;
        files.configure(file_search_mode::basic, {}, {root + "/private"}, {false, {root}});
        QVERIFY(!files.analysis_scope().allows(path));
        QCOMPARE(files.analysis_scope().key, key);
    }

    void replacement_never_inherits_a_stale_excerpt() {
        file_match old;
        old.path = "file.txt";
        old.size = 12;
        old.modified = 10;
        old.volume_device = "drive-a";
        old.excerpt = "previous text";
        auto current = old;
        current.excerpt.clear();
        QVERIFY(FileManager::merge_content({current}, {old}, 1, 0).first().by_content());
        current.modified = 20;
        QVERIFY(!FileManager::merge_content({current}, {old}, 1, 0).first().by_content());
        current.modified = 10;
        current.volume_device = "drive-b";
        QVERIFY(!FileManager::merge_content({current}, {old}, 1, 0).first().by_content());
    }

    void watches_an_edit_with_the_same_length_and_modification_time_data() {
        QTest::addColumn<bool>("paused_v1");
        QTest::newRow("live") << false;
        QTest::newRow("paused-v1") << true;
    }

    void watches_an_edit_with_the_same_length_and_modification_time() {
        QFETCH(bool, paused_v1);
        QTemporaryDir directory(QDir::current().filePath("rewrite-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        QVERIFY(QDir().mkpath(root));
        const auto path = root + "/statement.txt";
        const auto write = [&](const QByteArray &text, const QDateTime &time) {
            QFile file(path);
            return file.open(QIODevice::WriteOnly) && file.write(text) == text.size() && file.flush() &&
                   file.setFileTime(time, QFileDevice::FileModificationTime);
        };
        const auto yesterday = QDateTime::currentDateTime().addDays(-1);
        QVERIFY(write("alpha beta", yesterday));
        FileManager files(directory.filePath("profile"));
        files.configure(file_search_mode::selected, {root}, {}, {true, {root}});
        QTRY_COMPARE_WITH_TIMEOUT(files.analysis_progress().ready, 1, 10000);
        const auto lookup = [&](const QString &text) {
            const auto scope = files.analysis_scope();
            return content_index::find(scope, {}, 0, 5, [](file_match &) { return true; }, [] { return false; }, text);
        };
        const auto old = lookup("alpha");
        QCOMPARE(old.size(), 1);
        if (paused_v1) {
            files.pause_content(true);
            // A paused v1 cache has no revision columns, even when the file system exposes a revision.
            const auto cache = directory.filePath("profile/content-index.sqlite").toUtf8();
            sqlite3 *raw = nullptr;
            const auto result = sqlite3_open_v2(cache.constData(), &raw, SQLITE_OPEN_READWRITE, nullptr);
            const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database(raw, sqlite3_close);
            QCOMPARE(result, SQLITE_OK);
            foradeck::sqlite_execute(raw, "BEGIN; ALTER TABLE items DROP COLUMN revision;"
                                          "ALTER TABLE resume DROP COLUMN revision; PRAGMA user_version=1; COMMIT;");
        }
        if (paused_v1) {
            QVERIFY(old.first().revision);
            QVERIFY(lookup("alpha").isEmpty());
        }
        QVERIFY(write("gamma beta", yesterday));
        QCOMPARE(QFileInfo(path).lastModified().toMSecsSinceEpoch(), old.first().modified);
        QCOMPARE(QFileInfo(path).size(), old.first().size);
        QVERIFY(lookup("alpha").isEmpty());
        QVERIFY(!files.can_open_match(path, old.first().volume_root, old.first().volume_device, true, old.first().size,
                                      old.first().modified, old.first().revision));
        if (paused_v1)
            files.pause_content(false);
        QTRY_COMPARE_WITH_TIMEOUT(lookup("gamma").size(), 1, 10000);
        QVERIFY(lookup("alpha").isEmpty());
        QCOMPARE(lookup("gamma").first().added, old.first().added);
    }

    void live_updates_honor_content_pauses_and_exclusions() {
        QTemporaryDir directory(QDir::current().filePath("content-live-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        const auto excluded = root + "/private";
        const auto fresh = root + "/new.txt";
        const auto hidden = excluded + "/hidden.txt";
        QVERIFY(QDir().mkpath(excluded));
        const auto write = [](const QString &path, const QByteArray &text) {
            QFile file(path);
            return file.open(QIODevice::WriteOnly) && file.write(text) == text.size() && file.flush();
        };
        QVERIFY(write(root + "/original.txt", "originalcontent"));
        FileManager files(directory.filePath("profile"));
        files.configure(file_search_mode::selected, {root}, {excluded}, {true, {root}});
        const auto lookup = [&](const QString &text) {
            return content_index::find(
                files.analysis_scope(), {}, 0, 5, [](file_match &) { return true; }, [] { return false; }, text);
        };
        QTRY_COMPARE_WITH_TIMEOUT(files.analysis_progress().ready, 1, 10000);
        files.pause_content(true);
        QSignalSpy updates(&files, &FileManager::index_refreshed);
        QVERIFY(write(fresh, "pendingcontent"));
        QVERIFY(write(hidden, "excludedcontent"));
        QTRY_VERIFY_WITH_TIMEOUT(!updates.isEmpty(), 5000);
        QVERIFY(!files.indexing_contents());
        QCOMPARE(lookup("originalcontent").size(), 1);
        QVERIFY(lookup("pendingcontent").isEmpty());
        files.set_background_pause(true, false);
        files.set_processing_limits({processing_budget::profile::performance});
        files.accelerate(true);
        QVERIFY(!files.accelerating());
        QVERIFY(files.content_paused());
        files.pause_content(false);
        QVERIFY(!files.indexing_contents());
        files.set_background_pause(false, true);
        QVERIFY(!files.indexing_contents());
        QVERIFY(lookup("pendingcontent").isEmpty());
        files.set_background_pause(false, false);
        QTRY_COMPARE_WITH_TIMEOUT(lookup("pendingcontent").size(), 1, 10000);
        QTRY_VERIFY_WITH_TIMEOUT(!files.indexing_contents(), 10000);
        QCOMPARE(files.analysis_progress().ready, 2);
        // Persisted counts span the whole queue, even on a one-row page.
        content_queue::counts totals;
        QCOMPARE(content_queue::read(files.analysis_scope(), 1, 1, &totals).size(), 1);
        QCOMPARE(totals.ready, 2);
        QCOMPARE(totals.pending, 0);
        QVERIFY(!files.analysis_scope().allows(hidden));
        QVERIFY(lookup("excludedcontent").isEmpty());
        files.configure(file_search_mode::selected, {root}, {excluded, fresh}, {true, {root}});
        QVERIFY(!files.analysis_scope().allows(fresh));
        QTRY_COMPARE_WITH_TIMEOUT(files.analysis_progress().ready, 1, 10000);
        QVERIFY(lookup("pendingcontent").isEmpty());
        QCOMPARE(lookup("originalcontent").size(), 1);
    }

    void image_search_does_not_substitute_names() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath("mountain.jpg");
        QImage photo(20, 20, QImage::Format_RGB32);
        photo.fill(Qt::red);
        QVERIFY(photo.save(path));
        FileManager files(directory.filePath("profile"), {path});
        files.configure(file_search_mode::basic, {}, {});
        auto generation = std::make_shared<std::atomic<quint64>>(1);
        const auto search = [&](file_search_target target) {
            std::optional<QVector<file_match>> reply;
            QObject receiver;
            files.search(
                "mountain", 1, &receiver, [&](quint64, QVector<file_match> result) { reply = std::move(result); },
                generation, {}, {}, false, 1, 0, target);
            if (!QTest::qWaitFor([&] { return reply.has_value(); }, 10000))
                QTest::qFail("Search did not finish", __FILE__, __LINE__);
            return reply.value_or(QVector<file_match>{});
        };
        QCOMPARE(search(file_search_target::everywhere).value(0).name, QString("mountain.jpg"));
        QVERIFY(search(file_search_target::content).isEmpty());
    }

#ifndef Q_OS_WIN
    void replacing_an_approved_folder_with_a_link_does_not_extend_access() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto approved = directory.filePath("approved");
        const auto other = directory.filePath("other");
        QVERIFY(QDir().mkpath(other));
        QVERIFY(QFile::link(other, approved));
        FileManager files(directory.filePath("profile"));
        files.configure(file_search_mode::basic, {}, {}, {true, {approved}});
        QVERIFY(files.analysis_scope().roots.isEmpty());
    }

    void following_file_search_does_not_follow_replaced_roots_or_their_parents() {
        QTemporaryDir directory(QDir::current().filePath("linked-root-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto approved = directory.filePath("chosen");
        const auto other = directory.filePath("other");
        const auto nested = QString("/nested");
        const auto name = QString("/document.txt");
        for (const auto &parent : {approved, other}) {
            QVERIFY(QDir().mkpath(parent + nested));
            QFile file(parent + nested + name);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write("text"), 4);
        }
        FileManager files(directory.filePath("profile"));
        const auto configure = [&] {
            files.configure(file_search_mode::basic, {approved + nested}, {}, {true, {}, true, {}, true});
        };
        configure();
        QTRY_VERIFY_WITH_TIMEOUT(!files.indexing_names(), 15000);
        QVERIFY(files.analysis_scope().allows(approved + nested + name));
        QVERIFY(QDir().rename(approved, directory.filePath("original")));
        QVERIFY(QFile::link(other, approved));
        files.rescan();
        QTRY_VERIFY_WITH_TIMEOUT(!files.indexing_names(), 15000);
        QVERIFY(!files.analysis_scope().allows(approved + nested + name));
        QVERIFY(!files.analysis_scope().allows(other + nested + name));
        configure();
        QTRY_VERIFY_WITH_TIMEOUT(!files.indexing_names(), 15000);
        QVERIFY(!files.analysis_scope().allows(other + nested + name));
    }
#endif

    void unchanged_files_are_not_reencoded() {
        // The default temporary folder can be a tmpfs, deliberately outside the file index.
        QTemporaryDir temporary(QDir::current().filePath("photo-cache-XXXXXX"));
        QVERIFY(temporary.isValid());
        const auto root = temporary.filePath("photos");
        QVERIFY(QDir().mkpath(root));
        QImage photo(20, 20, QImage::Format_RGB32);
        photo.fill(Qt::red);
        for (const auto *name : {"01.png", "02.png", "03.png"})
            QVERIFY(photo.save(root + '/' + name));
        FileManager manager(temporary.filePath("profile"));
        QSignalSpy indexed(&manager, &FileManager::index_refreshed);
        manager.configure(file_search_mode::basic, {}, {}, {true, {root}, true});
        QTRY_VERIFY_WITH_TIMEOUT(!indexed.isEmpty(), 15000);
        const auto scope = manager.analysis_scope();
        int calls = 0;
        const auto encode = [&](const QString &) {
            ++calls;
            return QVector<content_index::frame>{{-1, unit_vector()}};
        };
        const auto cancelled = [] { return false; };
        const auto refresh = [&] { return content_index::refresh(scope, encode, cancelled, [](const auto &) {}); };
        QCOMPARE(refresh().ready, 3);
        QCOMPARE(calls, 3);
        const QFileInfo original(root + "/01.png");
        const image_sample sample{FileManager::saved_path_identity(original.filePath()), original.size(),
                                  original.lastModified().toMSecsSinceEpoch()};
        QCOMPARE(content_index::sample_vector(scope, sample), unit_vector());
        auto stale = sample;
        stale.revision = -1;
        QVERIFY(content_index::sample_vector(scope, stale).isEmpty());
        auto restricted = scope;
        restricted.exclusions << sample.path;
        QVERIFY(content_index::sample_vector(restricted, sample).isEmpty());
        manager.update_metadata(root + "/01.png", {"red"}, true);
        QCOMPARE(refresh().ready, 3);
        QCOMPARE(calls, 3);
        const auto found = [&](const content_scope &area) {
            return content_index::find(
                area, unit_vector(), 0.08f, 1, [](file_match &match) { return match.name == "02.png"; }, cancelled);
        };
        QCOMPARE(found(scope).size(), 1);
        QVERIFY(photo.scaled(60, 40).save(root + "/02.png"));
        QVERIFY(found(scope).isEmpty());
        QCOMPARE(refresh().ready, 3);
        QCOMPARE(calls, 4);
        QCOMPARE(found(scope).size(), 1);
        auto revoked = scope;
        revoked.exclusions.append(FileManager::saved_path_identity(root + "/02.png"));
        QVERIFY(found(revoked).isEmpty());
        QVERIFY(content_index::clear(scope.database));
        QVERIFY(found(scope).isEmpty());
        QVERIFY(!QFileInfo::exists(temporary.filePath("profile/content-index.sqlite")));
        QVERIFY(!manager.tags_for(root + "/01.png").isEmpty());
    }

    void model_catalog_is_offline_until_an_explicit_download() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ModelNetwork network;
        ContentModels models(directory.path());
        QVERIFY(!models.network);
        configure_models(models, network);
        for (const auto &pack : models.catalog()) {
            QVERIFY(!models.installed(pack.id));
            QVERIFY(model_catalog::assess(pack, models.inspect_machine(directory.path())).compatible);
        }
        QCoreApplication::processEvents();
        QVERIFY(!models.busy());
        QVERIFY(!models.has_files());
        QCOMPARE(network.requests, 0);
    }

    void rejected_model_update_preserves_active_pack_data() {
        QTest::addColumn<QByteArray>("last_file");
        QTest::addColumn<QUrl>("destination");
        QTest::addColumn<QByteArray>("range");
        QTest::addColumn<bool>("compatible");
        QTest::newRow("wrong-final-hash") << QByteArray("last-x") << QUrl{} << QByteArray{} << true;
        QTest::newRow("oversized-response") << QByteArray("last-b!") << QUrl{} << QByteArray{} << true;
        QTest::newRow("untrusted-final-url")
            << QByteArray("last-b") << QUrl("https://elsewhere.invalid/last.bin") << QByteArray{} << true;
        QTest::newRow("incorrect-range") << QByteArray("last-b") << QUrl{} << QByteArray("bytes 1-6/7") << true;
        QTest::newRow("engine-rejected") << QByteArray("last-b") << QUrl{} << QByteArray{} << false;
    }

    void rejected_model_update_preserves_active_pack() {
        QFETCH(QByteArray, last_file);
        QFETCH(QUrl, destination);
        QFETCH(QByteArray, range);
        QFETCH(bool, compatible);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ModelNetwork network;
        QString original;
        {
            ContentModels models(directory.path());
            install_first_pack(models, network);
            QVERIFY(models.installed(pack_a.id));
            original = models.active_directory(model_task::visuals);
            models.check_engine = [compatible](const auto &, const auto &) { return compatible; };
            models.download(pack_b.id);
            QTRY_VERIFY(network.pending("first.bin"));
            network.reply->respond("first-b");
            QTRY_VERIFY(network.pending("last.bin"));
            QCOMPARE(models.selected(model_task::visuals), pack_a.id);
            QCOMPARE(model_file(original, "first.bin"), QByteArray("first-a"));
            network.reply->respond(last_file, QNetworkReply::NoError, destination, range);
            QTRY_VERIFY(!models.busy());
            QVERIFY(!models.error().isEmpty());
            QCOMPARE(models.selected(model_task::visuals), pack_a.id);
            QCOMPARE(models.active_directory(model_task::visuals), original);
            QVERIFY(!models.installed(pack_b.id));
        }
        ContentModels reopened(directory.path());
        configure_models(reopened, network);
        QCOMPARE(reopened.selected(model_task::visuals), pack_a.id);
        QCOMPARE(reopened.active_directory(model_task::visuals), original);
        QCOMPARE(model_file(original, "first.bin"), QByteArray("first-a"));
        QCOMPARE(model_file(original, "last.bin"), QByteArray("last-a"));
        QCOMPARE(network.requests, 4);
    }

    void interrupted_model_update_retries_only_the_unverified_file() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ModelNetwork network;
        ContentModels models(directory.path());
        install_first_pack(models, network);
        QVERIFY(models.installed(pack_a.id));
        models.download(pack_b.id);
        QVERIFY(models.busy());
        QCOMPARE(models.transfer_id(), pack_b.id);
        QCOMPARE(models.transfer_size(), pack_b.bytes());
        QTRY_VERIFY(network.pending("first.bin"));
        network.reply->respond("first-b");
        QTRY_VERIFY(network.pending("last.bin"));
        QCOMPARE(models.received(), pack_b.files.first().bytes);
        network.reply->respond("las", QNetworkReply::RemoteHostClosedError);
        QTRY_VERIFY(!models.busy());
        QVERIFY(!models.error().isEmpty());
        QCOMPARE(models.selected(model_task::visuals), pack_a.id);

        models.download(pack_b.id);
        QTRY_VERIFY(network.pending("last.bin"));
        QCOMPARE(models.transferred(), 0);
        QCOMPARE(models.received(), pack_b.files.first().bytes);
        const auto range = network.reply->request().rawHeader("Range");
        QVERIFY(range.isEmpty() || range.startsWith("bytes=0-"));
        models.cancel();
        QTRY_VERIFY(!models.busy());
        QVERIFY(!network.pending("last.bin"));
        QVERIFY(models.error().isEmpty());
        QCOMPARE(models.selected(model_task::visuals), pack_a.id);
        QVERIFY(!models.installed(pack_b.id));

        models.download(pack_b.id);
        QTRY_VERIFY(network.pending("last.bin"));
        network.reply->respond("last-b", QNetworkReply::NoError, {}, "bytes 0-5/6");
        QTRY_VERIFY(!models.busy());
        QVERIFY2(models.error().isEmpty(), qPrintable(models.error()));
        QCOMPARE(models.selected(model_task::visuals), pack_b.id);
        const auto active = models.active_directory(model_task::visuals);
        QCOMPARE(model_file(active, "first.bin"), QByteArray("first-b"));
        QCOMPARE(model_file(active, "last.bin"), QByteArray("last-b"));
        models.use(pack_a.id);
        QTRY_VERIFY(!models.busy());
        QCOMPARE(models.selected(model_task::visuals), pack_a.id);
        QVERIFY(models.installed(pack_b.id));
        QCOMPARE(network.requests, 6);
    }

    void model_removal_waits_for_sessions_and_preserves_unmanaged_files() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ModelNetwork network;
        std::function<void()> released;
        ContentModels models(directory.path());
        install_first_pack(models, network);
        QVERIFY(models.installed(pack_a.id));
        const auto active = models.active_directory(model_task::visuals);
        QVERIFY(QDir::cleanPath(active).startsWith(directory.path() + '/'));
        QFile unrelated(QDir(active).filePath("notes.txt"));
        QVERIFY(unrelated.open(QIODevice::WriteOnly));
        QCOMPARE(unrelated.write("personal"), 8);
        unrelated.close();
        QCOMPARE(models.stored_bytes(pack_a.id), pack_a.bytes());
        models.set_release_handler([&](auto resume) { released = std::move(resume); });
        models.remove_pack(pack_a.id);
        QTRY_VERIFY(bool(released));
        QVERIFY(models.busy());
        QVERIFY(models.releasing());
        QCOMPARE(model_file(active, "first.bin"), QByteArray("first-a"));
        QCOMPARE(model_file(active, "last.bin"), QByteArray("last-a"));
        released();
        QTRY_VERIFY(!models.busy());
        QVERIFY2(models.error().isEmpty(), qPrintable(models.error()));
        QVERIFY(!models.installed(pack_a.id));
        QVERIFY(!QFileInfo::exists(QDir(active).filePath("first.bin")));
        QVERIFY(!QFileInfo::exists(QDir(active).filePath("last.bin")));
        QCOMPARE(model_file(active, "notes.txt"), QByteArray("personal"));
    }

    void partial_model_is_not_installed() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ContentModels models(directory.path());
        QVERIFY(!models.installed());
        QCOMPARE(models.download_bytes(), 1535640448LL);
        QVERIFY(!QDir(models.directory()).exists());
        QVERIFY(QDir().mkpath(models.directory()));
        QFile fake(models.directory() + "/tokenizer.json");
        QVERIFY(fake.open(QIODevice::WriteOnly));
        fake.write("not a model");
        fake.close();
        QVERIFY(!models.installed());
        QVERIFY(!ContentModels::verify(fake.fileName()));
        models.remove();
        QVERIFY(!fake.exists());
        QVERIFY(QDir(directory.path()).exists());
    }

    void install_from_pinned_source() {
        if (qEnvironmentVariable("FORADECK_TEST_MODEL_DOWNLOAD") != "1")
            QSKIP("The 1.43 GiB installation check requires explicit opt-in.");
        QTemporaryDir directory(QDir(QCoreApplication::applicationDirPath()).filePath("model-install-XXXXXX"));
        QVERIFY(directory.isValid());
        ContentModels models(directory.path());
        models.install();
        QVERIFY(models.downloading());
        models.cancel();
        QVERIFY(!models.downloading());
        QVERIFY(!models.installed());
        const auto resume = qEnvironmentVariable("FORADECK_TEST_PARTIAL_MODEL");
        QDateTime original;
        if (!resume.isEmpty()) {
            for (const auto *name : {"tokenizer.json", "vision_model.onnx"})
                QVERIFY(QFile::copy(resume + '/' + name, models.directory() + '/' + name));
            original = QFileInfo(models.directory() + "/vision_model.onnx").lastModified();
        }
        models.install();
        QTRY_VERIFY_WITH_TIMEOUT(!models.downloading(), 1200000);
        QVERIFY2(models.installed(), qPrintable(models.error()));
        if (original.isValid())
            QCOMPARE(QFileInfo(models.directory() + "/vision_model.onnx").lastModified(), original);
        for (const auto *name : {"tokenizer.json", "text_model.onnx", "vision_model.onnx"})
            QVERIFY(ContentModels::verify(models.directory() + '/' + name));
        models.remove();
        QVERIFY(!models.installed());
    }

    void image_input_is_bounded() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto path = dir.filePath("123.png");
        QImage image(31, 57, QImage::Format_ARGB32);
        image.fill(Qt::transparent);
        image.setPixelColor(15, 28, Qt::red);
        QVERIFY(image.save(path));
        const auto input = ContentWorker::pixels(path);
        QCOMPARE(input.size(), 3 * 224 * 224);
        QCOMPARE(input[0], 1.0f);
        QCOMPARE(input[224 * 224], 1.0f);
        QVERIFY(input[224 * 224 + 112 * 224 + 112] < -0.5f);
        QFile invalid(path);
        QVERIFY(invalid.open(QIODevice::WriteOnly));
        invalid.write("invalid");
        invalid.close();
        QVERIFY(ContentWorker::pixels(path).isEmpty());
    }

    void image_worker_matches_reference() {
        const auto root = qEnvironmentVariable("FORADECK_SIGLIP_FIXTURES");
        if (root.isEmpty())
            QSKIP("Set FORADECK_SIGLIP_FIXTURES to the local reference set to run CPU inference.");
        QVERIFY(ContentWorker::available());
        ContentWorker worker(root + "/model");
        const auto image = worker.image(root + "/photos/0332.jpg");
        QCOMPARE(image.size(), 768);
        const auto similarity = [&](const QString &phrase) {
            const auto text = worker.text(phrase);
            if (text.size() != image.size())
                return -1.0;
            return std::inner_product(image.cbegin(), image.cend(), text.cbegin(), 0.0);
        };
        // Qt and the reference PIL resampler differ slightly on large JPEGs.
        const auto russian = similarity(QStringLiteral("Собака с воздушным шариком"));
        const auto english = similarity("dog with a balloon");
        qInfo() << russian << english;
        QVERIFY(qAbs(russian - 0.124499) < 0.012);
        QVERIFY(qAbs(english - 0.146995) < 0.012);
        QVERIFY(similarity("snowy mountains") < english);
    }

    void local_photo_search() {
        const auto root = qEnvironmentVariable("FORADECK_SIGLIP_FIXTURES");
        if (root.isEmpty())
            QSKIP("Local model and reference photographs required.");
        QTemporaryDir directory(root + "/profile-XXXXXX");
        QVERIFY(directory.isValid());
        const auto photos = root + "/photos";
        FileManager files(directory.path());
        QVERIFY(install_test_model(root, files.models()->directory()));
        files.configure(file_search_mode::basic, {}, {}, {true, {photos}});
        QTRY_VERIFY_WITH_TIMEOUT(files.analysis_progress().ready >= 4, 45000);
        const auto path = FileManager::saved_path_identity(photos + "/0332.jpg");
        qInfo() << "Cache bytes" << QFileInfo(directory.filePath("content-index.sqlite")).size() << "for"
                << files.analysis_progress().ready << "photos";
        files.update_metadata(path, {"party"}, true);
        auto generation = std::make_shared<std::atomic<quint64>>(1);
        const auto search = [&](const QString &text, file_search_target target = file_search_target::everywhere) {
            QObject receiver;
            QVector<file_match> result;
            bool done = false;
            files.search(
                text, 1, &receiver,
                [&](quint64, QVector<file_match> rows) {
                    result = std::move(rows);
                    done = true;
                },
                generation, {}, {}, false, 1, 0, target);
            if (!QTest::qWaitFor([&] { return done; }, 30000))
                QTest::qFail("No search response", __FILE__, __LINE__);
            return result;
        };
        const auto query = QStringLiteral("собака с воздушным шариком");
        QVERIFY(search(query, file_search_target::names).isEmpty());
        QCOMPARE(search(query).value(0).path, path);
        QCOMPARE(search(query + QStringLiteral(" фото")).value(0).path, path);
        QVERIFY(search(query + QStringLiteral(" видео"), file_search_target::content).isEmpty());
        QCOMPARE(search("dog with a balloon", file_search_target::content).value(0).path, path);
        QCOMPARE(search(query + " .jpg #party -#draft").value(0).path, path);
        QVERIFY(search(query + " .png #party").isEmpty());
        QVERIFY(search(query + " -#party .jpg", file_search_target::content).isEmpty());
        QCOMPARE(search("0332.jpg").value(0).path, path);
        QCOMPARE(search("*.jpg #party").value(0).path, path);
        files.pause_content(true);
        QCOMPARE(search(query).value(0).path, path);
        files.clear_content_index();
        QTRY_VERIFY_WITH_TIMEOUT(!content_index::exists(files.analysis_scope().database), 10000);
        QVERIFY(search(query).isEmpty());
        QCOMPARE(search("0332.jpg").value(0).path, path);
        QVERIFY(files.is_favorite(path));
        QVERIFY(search("0332.jpg", file_search_target::content).isEmpty());
        files.configure(file_search_mode::basic, {}, {}, {false, {photos}});
        QCOMPARE(search("0332.jpg").value(0).path, path);
        QVERIFY(search(query).isEmpty());
    }
};
QTEST_GUILESS_MAIN(ContentSearchTest)
#include "content_search_test.moc"
