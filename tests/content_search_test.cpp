#include <numeric>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

#include "content_search_fixture.h"
#include "ContentIndex.h"
#include "ContentModels.h"
#include "ContentWorker.h"
#include "FileManager.h"

namespace {
QStringList exclusions(const QString &source) {
    auto paths = FileManager::volume_roots();
    const auto path = FileManager::saved_path_identity(source);
    paths.removeIf(
        [&](const QString &root) { return path == root || path.startsWith(root.endsWith('/') ? root : root + '/'); });
    for (const auto location :
         {QStandardPaths::DesktopLocation, QStandardPaths::DocumentsLocation, QStandardPaths::DownloadLocation})
        paths.append(QStandardPaths::writableLocation(location));
    return paths;
}

QVector<float> unit_vector() {
    QVector<float> result(ContentWorker::dimensions);
    result[0] = 1;
    return result;
}
}

class ContentSearchTest : public QObject {
    Q_OBJECT
private slots:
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
        files.configure(file_search_mode::basic, {root}, exclusions(root));
        QVERIFY(!files.analysis_scope().allows(path));
        files.configure(file_search_mode::basic, {}, exclusions(root) + QStringList{root + "/private"}, {true, {root}});
        QVERIFY(files.analysis_scope().allows(path));
        auto other_volume = files.analysis_scope();
        other_volume.volumes.insert(FileManager::saved_path_identity(root), "another-drive");
        QVERIFY(!other_volume.allows(path));
        QVERIFY(!files.analysis_scope().allows(elsewhere));
        QVERIFY(!files.analysis_scope().allows(root + "/private/06.png"));
        QVERIFY(!QFileInfo::exists(directory.filePath("profile/content-index.sqlite")));
        const auto key = files.analysis_scope().key;
        files.configure(file_search_mode::basic, {}, exclusions(root) + QStringList{root + "/private"},
                        {false, {root}});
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

    void image_search_does_not_substitute_names() {
        QTemporaryDir directory;
        const auto path = directory.filePath("mountain.jpg");
        QImage photo(20, 20, QImage::Format_RGB32);
        photo.fill(Qt::red);
        QVERIFY(photo.save(path));
        FileManager files(directory.filePath("profile"), {path});
        files.configure(file_search_mode::basic, {}, exclusions(directory.path()));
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
        const auto approved = directory.filePath("approved");
        const auto other = directory.filePath("other");
        QVERIFY(QDir().mkpath(other));
        QVERIFY(QFile::link(other, approved));
        FileManager files(directory.filePath("profile"));
        files.configure(file_search_mode::basic, {}, exclusions(other), {true, {approved}});
        QVERIFY(files.analysis_scope().roots.isEmpty());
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
        manager.configure(file_search_mode::basic, {}, exclusions(root), {true, {root}, true});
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
        files.configure(file_search_mode::basic, {}, exclusions(photos), {true, {photos}});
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
        files.configure(file_search_mode::basic, {}, exclusions(photos), {false, {photos}});
        QCOMPARE(search("0332.jpg").value(0).path, path);
        QVERIFY(search(query).isEmpty());
    }
};
QTEST_GUILESS_MAIN(ContentSearchTest)
#include "content_search_test.moc"
