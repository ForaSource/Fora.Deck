#include <miniz.h>
#include <QDir>
#include <QFile>
#include <QFontDatabase>
#include <QPainter>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

#include "content_search_fixture.h"
#include "ContentModels.h"
#include "ContentOcr.h"
#include "ContentWorker.h"
#include "FileManager.h"

namespace {
bool write_file(const QString &path, const QByteArray &data) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}
bool archive(const QString &path, const char *member, const QByteArray &text) {
    mz_zip_archive zip{};
    void *bytes = nullptr;
    size_t size = 0;
    if (!mz_zip_writer_init_heap(&zip, 0, 0))
        return false;
    bool ok = mz_zip_writer_add_mem(&zip, member, text.constData(), text.size(), MZ_DEFAULT_COMPRESSION) &&
              mz_zip_writer_finalize_heap_archive(&zip, &bytes, &size);
    mz_zip_writer_end(&zip);
    if (ok)
        ok = write_file(path, QByteArray(static_cast<const char *>(bytes), static_cast<qsizetype>(size)));
    mz_free(bytes);
    return ok;
}
QStringList excluded_from_scan(const QString &source) {
    const auto path = FileManager::saved_path_identity(source);
    auto result = FileManager::volume_roots();
    result.removeIf(
        [&](const QString &root) { return path == root || path.startsWith(root.endsWith('/') ? root : root + '/'); });
    for (auto location :
         {QStandardPaths::DesktopLocation, QStandardPaths::DocumentsLocation, QStandardPaths::DownloadLocation})
        result.append(QStandardPaths::writableLocation(location));
    return result;
}
QVector<file_match> find_files(FileManager &manager, const QString &text, int limit = 10,
                               file_search_target target = file_search_target::content) {
    std::optional<QVector<file_match>> reply;
    QObject receiver;
    manager.search(
        text, 1, &receiver, [&](quint64, QVector<file_match> matches) { reply = std::move(matches); },
        std::make_shared<std::atomic<quint64>>(1), {}, {}, false, limit, 0, target);
    if (!QTest::qWaitFor([&] { return reply.has_value(); }, 45000))
        QTest::qFail("No response from content search", __FILE__, __LINE__);
    return reply.value_or(QVector<file_match>{});
}
}

class ContentFormatsTest : public QObject {
    Q_OBJECT
private slots:
    void ocr_without_visual_model() {
        if (!qEnvironmentVariableIsSet("FORADECK_TEST_OCR"))
            QSKIP("Set FORADECK_TEST_OCR to exercise a local OCR engine.");
        QVERIFY(content_ocr::available());
        QTemporaryDir directory(QDir::current().filePath("text-image-XXXXXX"));
        const auto root = directory.filePath("photos");
        QVERIFY(QDir().mkpath(root));
        QImage screenshot(750, 150, QImage::Format_RGB32);
        screenshot.fill(Qt::white);
        QPainter painter(&screenshot);
        const int font = QFontDatabase::addApplicationFont(QFINDTESTDATA("../assets/fonts/inter-regular.ttf"));
        QVERIFY(font >= 0);
        painter.setFont(QFont(QFontDatabase::applicationFontFamilies(font).first(), 34));
        painter.drawText(screenshot.rect(), Qt::AlignCenter, "Error LNK2019");
        painter.end();
        const auto source = root + "/004.png";
        QVERIFY(screenshot.save(source));
        QVERIFY(content_ocr::extract(source, [] { return true; }).isEmpty());
        content_settings options{true, {root}};
        options.features.photos = false;
        options.features.ocr = true;
        FileManager files(directory.filePath("profile"));
        files.configure(file_search_mode::basic, {}, excluded_from_scan(root), options);
        QTRY_VERIFY_WITH_TIMEOUT(files.analysis_progress().ready + files.analysis_progress().skipped > 0, 30000);
        QCOMPARE(files.analysis_progress().ready, 1);
        const auto hits = find_files(files, "LNK2019");
        QCOMPARE(hits.value(0).name, QString("004.png"));
        QVERIFY(hits.front().excerpt.contains("LNK2019"));
        QCOMPARE(find_files(files, "today *.png", 1, file_search_target::ocr).value(0).name, QString("004.png"));
        QVERIFY(find_files(files, "*.png", 1, file_search_target::documents).isEmpty());
        options.features.ocr = false;
        files.configure(file_search_mode::basic, {}, excluded_from_scan(root), options);
        QVERIFY(find_files(files, "LNK2019").isEmpty());
        QVERIFY(find_files(files, "*.png", 1, file_search_target::ocr).isEmpty());
    }

    void restart_reuses_documents_and_checks_missing_links() {
        QTemporaryDir directory(QDir::current().filePath("restart-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("documents");
        const auto profile = directory.filePath("profile");
        QVERIFY(QDir().mkpath(root));
        QVERIFY(write_file(root + "/001.txt", "persistent phrase"));
        QVERIFY(write_file(root + "/002.txt", "replaceable phrase"));
        QVERIFY(write_file(root + "/003.txt", "discarded phrase"));
        const auto configure = [&](FileManager &files) {
            files.configure(file_search_mode::basic, {}, excluded_from_scan(root), {true, {root}});
        };
        {
            FileManager files(profile);
            configure(files);
            QTRY_COMPARE_WITH_TIMEOUT(files.analysis_progress().ready, 3, 30000);
        }
        QVERIFY(write_file(root + "/002.txt", "updated document text"));
        QVERIFY(QFile::remove(root + "/003.txt"));
        FileManager reopened(profile);
        QSignalSpy scans(&reopened, &FileManager::index_refreshed);
        configure(reopened);
        QCOMPARE(find_files(reopened, "persistent phrase").value(0).name, QString("001.txt"));
        QVERIFY(find_files(reopened, "discarded").isEmpty());
        QVERIFY(find_files(reopened, "replaceable").isEmpty());
        QTRY_COMPARE_WITH_TIMEOUT(reopened.analysis_progress().ready, 2, 20000);
        QCOMPARE(reopened.analysis_progress().reused, 1);
        QCOMPARE(find_files(reopened, "updated document").value(0).name, QString("002.txt"));
        QTRY_COMPARE_WITH_TIMEOUT(reopened.analysis_progress().total, 2, 15000);
        QVERIFY(scans.isEmpty());
    }

    void manual_pause_survives_game_exit() {
        QTemporaryDir directory(QDir::current().filePath("pause-check-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("notes");
        QVERIFY(QDir().mkpath(root));
        QVERIFY(write_file(root + "/1.txt", "cached record"));
        FileManager files(directory.filePath("profile"));
        files.configure(file_search_mode::basic, {}, excluded_from_scan(root), {true, {root}});
        QTRY_COMPARE_WITH_TIMEOUT(files.analysis_progress().ready, 1, 20000);
        files.set_background_pause(true, false);
        files.pause_content(true);
        files.set_background_pause(false, false);
        QVERIFY(files.content_paused());
        QCOMPARE(find_files(files, "cached record").size(), 1);
        files.set_background_pause(false, true);
        files.pause_content(false);
        QVERIFY(files.background_paused());
        files.set_background_pause(false, false);
        QVERIFY(!files.background_paused());
        QTRY_COMPARE_WITH_TIMEOUT(files.analysis_progress().reused, 1, 10000);
    }

    void moments_are_grouped_and_resume_after_interruption() {
        QTemporaryDir directory(QDir::current().filePath("scene-check-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("clips");
        QVERIFY(QDir().mkpath(root));
        QVERIFY(write_file(root + "/000.mp4", "test fixture for controlled decoder"));
        FileManager files(directory.filePath("profile"));
        QSignalSpy indexed(&files, &FileManager::index_refreshed);
        files.configure(file_search_mode::basic, {}, excluded_from_scan(root), {true, {root}, true});
        QTRY_VERIFY_WITH_TIMEOUT(!indexed.isEmpty(), 20000);
        auto scope = files.analysis_scope();
        bool stop = false;
        bool resumed = false;
        QVector<float> vector(ContentWorker::dimensions);
        vector[0] = 1;
        const auto encode = [&](const QString &, QVector<content_index::frame> &partial) {
            if (partial.isEmpty()) {
                partial.append({1000, vector});
                stop = true;
                return QVector<content_index::frame>{};
            }
            resumed = true;
            partial += QVector<content_index::frame>{{4500, vector}, {20000, vector}, {40000, vector}};
            return partial;
        };
        const auto update = [&] {
            return content_index::refresh(scope, {}, [&] { return stop; }, [](auto) {}, encode);
        };
        scope.features.quota_bytes = 1;
        QVERIFY(update().quota_reached);
        scope.features.quota_bytes = 10000000;
        QCOMPARE(update().ready, 0);
        QVERIFY(stop);
        stop = false;
        QCOMPARE(update().ready, 1);
        QVERIFY(resumed);
        const auto matches =
            content_index::find(scope, vector, 0.5f, 1, [](auto &) { return true; }, [] { return false; });
        QCOMPARE(matches.size(), 1);
        QCOMPARE(matches.front().moments, (QVector<qint64>{1000, 20000, 40000}));
        QCOMPARE(find_files(files, "*.mp4", 1, file_search_target::video).value(0).name, QString("000.mp4"));
        QVERIFY(find_files(files, "*.mp4", 1, file_search_target::photos).isEmpty());
    }

    void documents_without_a_model() {
        QTemporaryDir directory(QDir::current().filePath("docs-test-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("documents");
        QVERIFY(QDir().mkpath(root + "/node_modules"));
        QVERIFY(write_file(root + "/001.txt", QStringLiteral("Первая строка\nПлан поездки в Казань").toUtf8()));
        QVERIFY(write_file(root + "/002.md", "# Purple meadow\n\nmore words\nC++ reference and foo_bar.cpp\n"
                                             "A log entry\nsubsystem log\nSystem log"));
        QVERIFY(write_file(root + "/003.csv", "town,value\nMadrid,750"));
        QVERIFY(write_file(root + "/004.srt", "1\n00:00:01,000 --> 00:00:04,000\nOpening credits\n"));
        QVERIFY(write_file(root + "/005.txt", QByteArray::fromHex("fffe10044004310443043704")));
        QVERIFY(archive(root + "/006.docx", "word/document.xml",
                        QStringLiteral("<w:document xmlns:w='urn:test'><w:body><w:p><w:r><w:t>Договор на "
                                       "</w:t></w:r><w:r><w:t>поставку</w:t></w:r></w:p></w:body></w:document>")
                            .toUtf8()));
        QVERIFY(archive(root + "/007.odt", "content.xml", "<doc xmlns:t='urn:test'><t:p>Beach holiday</t:p></doc>"));
        QVERIFY(archive(root + "/008.xlsx", "xl/sharedStrings.xml", "<sst><si><t>Quarterly revenue</t></si></sst>"));
        QVERIFY(archive(root + "/009.pptx", "ppt/slides/slide2.xml", "<s><p><r><t>Festival schedule</t></r></p></s>"));
        QVERIFY(write_file(root + "/010.pdf", search_test_pdf()));
        QVERIFY(write_file(root + "/011.rtf",
                           R"({\rtf1\ansi Green garden\par \uc1\u1042\'c2\u1077\'e5\u1095\'f7\u1077\'e5\u1088\'f0})"));
        QVERIFY(archive(root + "/012.epub", "OEBPS/chapter.xhtml",
                        "<html><body><p>Chapter twelve</p><script>hiddenmarker</script></body></html>"));
        QVERIFY(write_file(root + "/invalid.txt", QByteArray("hiddenmarker\0more", 17)));
        QVERIFY(write_file(root + "/bad.docx", "hiddenmarker"));
        QVERIFY(write_file(root + "/bad.pdf", "%PDF-1.6 hiddenmarker"));
        QVERIFY(write_file(root + "/node_modules/thirdparty.txt", "hiddenmarker"));
        QVERIFY(write_file(root + "/renamed.txt", "MZhiddenmarker"));
        QVERIFY(write_file(root + "/CMakeLists.txt", "hiddenmarker"));
        for (const auto *name : {"sample.exe", "library.dll", "code.py", "data.bin", "code.cpp", "main.rs", "script.js",
                                 "tool.ps1", "program.tex"})
            QVERIFY(write_file(root + '/' + name, "hiddenmarker"));
        FileManager files(directory.filePath("profile"));
        QSignalSpy indexed(&files, &FileManager::index_refreshed);
        files.configure(file_search_mode::basic, {}, excluded_from_scan(root), {true, {root}});
        QTRY_VERIFY_WITH_TIMEOUT(!indexed.isEmpty(), 30000);
        QVERIFY(!files.models()->installed());
        QVERIFY(files.content_available());
        QTRY_COMPARE_WITH_TIMEOUT(files.analysis_progress().ready, 12, 15000);
        const auto queries = QStringList{QStringLiteral("план поездки"),
                                         "purple meadow",
                                         "Madrid",
                                         "opening credits",
                                         QStringLiteral("арбуз"),
                                         QStringLiteral("договор на поставку"),
                                         "beach holiday",
                                         "quarterly revenue",
                                         "festival schedule",
                                         "lemon orchard",
                                         "green garden",
                                         "chapter twelve"};
        for (qsizetype i = 0; i < queries.size(); ++i) {
            const auto hits = find_files(files, queries[i], 1);
            QVERIFY2(hits.size() == 1, qPrintable(queries[i]));
            QVERIFY(!hits.front().excerpt.isEmpty());
            QCOMPARE(QFileInfo(hits.front().name).baseName().toInt(), i + 1);
        }
        QCOMPARE(find_files(files, "750 .csv").value(0).name, QString("003.csv"));
        const auto lemon = find_files(files, "Lemon orchard").value(0);
        QCOMPARE(lemon.text_position, 3);
        QVERIFY(lemon.excerpt.contains("Lemon orchard"));
        QVERIFY(!lemon.context.contains("Red"));
        const auto log = find_files(files, "system log").value(0);
        QCOMPARE(log.text_position, 7);
        QCOMPARE(log.highlights.size(), 1);
        const auto [start, length] = log.highlights.first();
        QCOMPARE(log.context.mid(start, length), QString("System log"));
        QCOMPARE(find_files(files, "purple log").value(0).text_position, 1);
        QVERIFY(find_files(files, "\"purple log\"").isEmpty());
        QCOMPARE(find_files(files, QStringLiteral("Казань")).value(0).text_position, 2);
        QCOMPARE(find_files(files, QStringLiteral("поставку")).value(0).text_position, 1);
        QVERIFY(find_files(files, QStringLiteral("\"поездки План\"")).isEmpty());
        QCOMPARE(find_files(files, QStringLiteral("\"План поездки\"")).value(0).name, QString("001.txt"));
        QVERIFY(find_files(files, "\"purple words\"").isEmpty());
        QVERIFY(find_files(files, "\"foo bar cpp\"").isEmpty());
        QCOMPARE(find_files(files, "foo_bar.cpp").value(0).name, QString("002.md"));
        QCOMPARE(find_files(files, "\"C++\"").value(0).name, QString("002.md"));
        QVERIFY(find_files(files, "\"C--\"").isEmpty());
        QCOMPARE(find_files(files, QStringLiteral("вечер .rtf")).value(0).name, QString("011.rtf"));
        QVERIFY(find_files(files, "hiddenmarker").isEmpty());
        files.update_metadata(root + "/006.docx", {"work"}, true);
        QCOMPARE(find_files(files, QStringLiteral("поставку .docx #work")).value(0).name, QString("006.docx"));
        QVERIFY(find_files(files, QStringLiteral("поставку -#work")).isEmpty());
        QVERIFY(write_file(root + "/001.txt", "Changed content"));
        QVERIFY(find_files(files, QStringLiteral("Казань")).isEmpty());
        files.rescan();
        QTRY_VERIFY_WITH_TIMEOUT(indexed.size() > 1, 30000);
        QTRY_VERIFY_WITH_TIMEOUT(find_files(files, "changed content").size() == 1, 10000);
    }

    void scene_after_intro() {
        const auto fixture = qEnvironmentVariable("FORADECK_SIGLIP_FIXTURES");
        if (fixture.isEmpty() || !QFileInfo::exists(fixture + "/video/0481.mp4"))
            QSKIP("Set up the optional silent video reference set and FFmpeg.");
        QTemporaryDir temp(fixture + "/video-profile-XXXXXX");
        QVERIFY(temp.isValid());
        FileManager files(temp.path());
        QVERIFY(install_test_model(fixture, files.models()->directory()));
        const auto root = fixture + "/video";
        files.configure(file_search_mode::basic, {}, excluded_from_scan(root), {true, {root}});
        QTRY_COMPARE_WITH_TIMEOUT(files.analysis_progress().ready, QDir(root).entryList(QDir::Files).size(), 60000);
        auto hits = find_files(files, QStringLiteral("собака с воздушным шариком"));
        QStringList names;
        for (const auto &hit : hits) {
            names.append(hit.name);
            QCOMPARE(hit.moment_ms, 5000);
            QCOMPARE(hit.moments, QVector<qint64>{5000});
        }
        names.sort();
        QCOMPARE(names, QDir(root).entryList(QDir::Files, QDir::Name));
        QCOMPARE(find_files(files, "dog with a balloon .mp4", 1).value(0).name, QString("0481.mp4"));
    }

    void corrupt_tokenizer_keeps_document_search() {
        const auto fixture = qEnvironmentVariable("FORADECK_SIGLIP_FIXTURES");
        if (fixture.isEmpty())
            QSKIP("Local model and reference photographs required.");
        QTemporaryDir temp(fixture + "/damaged-XXXXXX");
        QVERIFY(temp.isValid());
        FileManager files(temp.path());
        const auto models = files.models()->directory();
        QVERIFY(install_test_model(fixture, models));
        // Replace the temporary link instead of modifying the reference weights.
        const auto tokenizer = models + "/tokenizer.json";
        const auto length = QFileInfo(tokenizer).size();
        QVERIFY(QFile::remove(tokenizer));
        QFile bad(tokenizer);
        QVERIFY(bad.open(QIODevice::WriteOnly) && bad.resize(length));
        bad.close();
        const auto root = temp.filePath("content");
        QVERIFY(QDir().mkpath(root));
        QVERIFY(write_file(root + "/073.txt", "unusual document words"));
        QVERIFY(QFile::copy(fixture + "/photos/0332.jpg", root + "/092.jpg"));
        files.configure(file_search_mode::basic, {}, excluded_from_scan(root), {true, {root}});
        QTRY_COMPARE_WITH_TIMEOUT(files.analysis_progress().ready, 2, 30000);
        QCOMPARE(find_files(files, "unusual document words").value(0).name, QString("073.txt"));
        QVERIFY(!files.models()->installed());
        QVERIFY(!files.models()->error().isEmpty());
        QCOMPARE(find_files(files, "unusual document words").value(0).name, QString("073.txt"));
    }
};
QTEST_MAIN(ContentFormatsTest)
#include "content_formats_test.moc"
