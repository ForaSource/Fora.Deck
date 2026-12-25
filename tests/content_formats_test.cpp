#include <miniz.h>
#include <QDir>
#include <QFile>
#include <QFontDatabase>
#include <QPainter>
#include <QPdfWriter>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

#include "content_search_fixture.h"
#include "ContentModels.h"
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
QVector<file_match> find_files(FileManager &manager, const QString &text, int limit = 10) {
    std::optional<QVector<file_match>> reply;
    QObject receiver;
    manager.search(
        text, 1, &receiver, [&](quint64, QVector<file_match> matches) { reply = std::move(matches); },
        std::make_shared<std::atomic<quint64>>(1), {}, {}, false, limit, 0, file_search_target::content);
    if (!QTest::qWaitFor([&] { return reply.has_value(); }, 45000))
        QTest::qFail("No response from content search", __FILE__, __LINE__);
    return reply.value_or(QVector<file_match>{});
}
}

class ContentFormatsTest : public QObject {
    Q_OBJECT
private slots:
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

    void documents_without_a_model() {
        QTemporaryDir directory(QDir::current().filePath("docs-test-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("documents");
        QVERIFY(QDir().mkpath(root + "/node_modules"));
        QVERIFY(write_file(root + "/001.txt", QStringLiteral("Первая строка\nПлан поездки в Казань").toUtf8()));
        QVERIFY(write_file(root + "/002.md", "# Purple meadow\n\nmore words"));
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
        {
            const auto font = QFontDatabase::addApplicationFont(QFINDTESTDATA("../assets/fonts/inter-regular.ttf"));
            QVERIFY(font >= 0);
            QPdfWriter pdf(root + "/010.pdf");
            QPainter painter(&pdf);
            QVERIFY(painter.isActive());
            painter.setFont(QFont(QFontDatabase::applicationFontFamilies(font).first(), 14));
            painter.drawText(100, 300, "First page");
            QVERIFY(pdf.newPage());
            painter.drawText(100, 300, "Lemon orchard");
        }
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
        QVERIFY(find_files(files, QStringLiteral("\"поездки План\"")).isEmpty());
        QCOMPARE(find_files(files, QStringLiteral("\"План поездки\"")).value(0).name, QString("001.txt"));
        QVERIFY(find_files(files, "\"purple words\"").isEmpty());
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
