#include <cstring>
#include <initializer_list>
#include <memory>
#include <miniz.h>
#include <QDataStream>
#include <QDir>
#include <QFile>
#include <QFontDatabase>
#include <QMap>
#include <QPainter>
#include <QTemporaryDir>
#include <QtEndian>
#include <QtTest>
#include <stdexcept>
#include <utility>

#include "content_search_fixture.h"
#include "ContentDocuments.h"
#include "ContentModels.h"
#include "ContentOcr.h"
#include "ContentSpeech.h"
#include "ContentVideo.h"
#include "ContentWorker.h"
#include "file_manager_fixture.h"
#include "FileManager.h"
#include "SqliteHelpers.h"

namespace {
// Store only GGML metadata. A validator that tries to read any tensor payload will fail.
class ModelBytes : public QIODevice {
public:
    QMap<qint64, QByteArray> records;
    qint64 length = 0;
    qint64 size() const override { return length; }

private:
    qint64 readData(char *out, qint64 requested) override {
        auto it = records.upperBound(pos());
        if (it == records.begin())
            return -1;
        --it;
        const auto offset = pos() - it.key();
        if (offset >= it.value().size())
            return -1;
        const auto count = qMin<qint64>(requested, it.value().size() - offset);
        std::memcpy(out, it.value().constData() + offset, count);
        return count;
    }
    qint64 writeData(const char *, qint64) override { return -1; }
};

bool write_file(const QString &path, const QByteArray &data) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
}
bool write_archive_fixture(const QString &path, std::initializer_list<QPair<const char *, QByteArray>> members) {
    mz_zip_archive zip{};
    void *bytes = nullptr;
    size_t size = 0;
    if (!mz_zip_writer_init_heap(&zip, 0, 0))
        return false;
    bool ok = true;
    for (const auto &[member, text] : members)
        if (!mz_zip_writer_add_mem(&zip, member, text.constData(), text.size(), MZ_DEFAULT_COMPRESSION)) {
            ok = false;
            break;
        }
    ok = ok && mz_zip_writer_finalize_heap_archive(&zip, &bytes, &size);
    mz_zip_writer_end(&zip);
    if (ok)
        ok = write_file(path, QByteArray(static_cast<const char *>(bytes), static_cast<qsizetype>(size)));
    mz_free(bytes);
    return ok;
}
bool write_archive_fixture(const QString &path, const char *member, const QByteArray &text) {
    return write_archive_fixture(path, {{member, text}});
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
    FileManagerFixture fixture_sources;
private slots:
    void whisper_model_format_data() {
        QTest::addColumn<int>("state");
        QTest::addColumn<int>("layers");
        QTest::addColumn<bool>("quantized");
        QTest::addColumn<qint64>("file_size");
        QTest::newRow("tiny") << 384 << 4 << false << qint64(77691713);
        QTest::newRow("tiny-q5_1") << 384 << 4 << true << qint64(32152673);
        QTest::newRow("base") << 512 << 6 << false << qint64(147951465);
        QTest::newRow("small") << 768 << 12 << false << qint64(487601967);
        QTest::newRow("large-v3") << 1280 << 32 << false << qint64(3095033483);
    }

    void whisper_model_format() {
        QFETCH(int, state);
        QFETCH(int, layers);
        QFETCH(bool, quantized);
        QFETCH(qint64, file_size);
        ModelBytes model;
        QVERIFY(model.open(QIODevice::ReadOnly | QIODevice::Unbuffered));
        const int vocab = layers == 32 ? 51866 : 51865;
        const int mels = layers == 32 ? 128 : 80;
        auto &header = model.records[0];
        QDataStream out(&header, QIODevice::WriteOnly);
        out.setByteOrder(QDataStream::LittleEndian);
        out << 0x67676d6c << vocab << 1500 << state << state / 64 << layers << 448 << state << state / 64 << layers
            << mels << (quantized ? 2009 : 1) << mels << 201;
        QVERIFY(out.device()->seek(out.device()->pos() + 4 * mels * 201));
        out << 50257;
        const auto first_token = out.device()->pos();
        // Match the multilingual tokenizer's serialized size with synthetic, distinct token bytes.
        for (int i = 0; i < 50256; ++i) {
            const auto token = QByteArray::number(i).rightJustified(i < 5521 ? 7 : 6, '0');
            out << qint32(token.size());
            out.writeRawData(token.constData(), token.size());
        }
        out << 0;
        model.length = header.size();
        const auto first_tensor = model.length;
        const auto add = [&](const QByteArray &name, int type, std::initializer_list<int> dimensions) {
            QDataStream record(&model.records[model.length], QIODevice::WriteOnly);
            record.setByteOrder(QDataStream::LittleEndian);
            record << qint32(dimensions.size()) << qint32(name.size()) << type;
            qint64 count = 1;
            for (int axis : dimensions) {
                record << axis;
                count *= axis;
            }
            record.writeRawData(name.constData(), name.size());
            model.length += record.device()->pos() + count * (type == 7 ? 24 : type == 1 ? 64 : 128) / 32;
        };
        const int matrix = quantized ? 7 : 1;
        add("encoder.positional_embedding", 0, {state, 1500});
        add("encoder.conv1.weight", 1, {3, mels, state});
        add("encoder.conv2.weight", 1, {3, state, state});
        add("encoder.conv1.bias", 0, {1, state});
        add("encoder.conv2.bias", 0, {1, state});
        add("decoder.token_embedding.weight", matrix, {state, vocab});
        add("decoder.positional_embedding", 0, {state, 448});
        for (const auto &side : {QByteArray("encoder"), QByteArray("decoder")}) {
            const bool decoder = side == "decoder";
            for (const char *key : {"bias", "weight"})
                add(side + (decoder ? ".ln." : ".ln_post.") + key, 0, {state});
            for (int i = 0; i < layers; ++i) {
                const auto block = side + ".blocks." + QByteArray::number(i) + '.';
                add(block + "mlp.0.weight", matrix, {state, 4 * state});
                add(block + "mlp.2.weight", matrix, {4 * state, state});
                add(block + "mlp.0.bias", 0, {4 * state});
                add(block + "mlp.2.bias", 0, {state});
                for (const char *key : {"bias", "weight"})
                    add(block + "mlp_ln." + key, 0, {state});
                for (int j = 0; j < (decoder ? 2 : 1); ++j) {
                    const auto attention = block + (j ? "cross_attn" : "attn");
                    add(attention + "_ln.bias", 0, {state});
                    add(attention + "_ln.weight", 0, {state});
                    for (const char *key : {"query", "value", "key", "out"})
                        add(attention + '.' + key + ".weight", matrix, {state, state});
                    for (const char *key : {"query", "value", "out"})
                        add(attention + '.' + key + ".bias", 0, {state});
                }
            }
        }
        QCOMPARE(model.length, file_size);
        using content_speech::detail::valid_ggml;
        QVERIFY(valid_ggml(model));
        if (layers != 4 || quantized)
            return;
        const auto corrupt = [&](QByteArray &bytes, qint64 offset, qint32 value) {
            const auto original = qFromLittleEndian<qint32>(bytes.constData() + offset);
            qToLittleEndian(value, bytes.data() + offset);
            QVERIFY(!valid_ggml(model));
            qToLittleEndian(original, bytes.data() + offset);
        };
        corrupt(header, 0, 0x46554747); // GGUF
        corrupt(header, 7 * 4, 512);    // mismatched decoder state
        corrupt(header, 11 * 4, 99);    // unsupported ftype
        corrupt(header, 13 * 4, -1);    // bad filter dimensions
        corrupt(header, first_token, 0x7fffffff);
        auto &record = model.records[first_tensor];
        corrupt(record, 0, 5);
        corrupt(record, 4, -1);
        corrupt(record, 8, 1);
        corrupt(record, 12, 0x7fffffff);
        corrupt(record, 20, 0); // unknown tensor name
        --model.length;
        QVERIFY(!valid_ggml(model));
        model.length += 2;
        QVERIFY(!valid_ggml(model));
        model.length = file_size;
        model.records.remove(model.records.lastKey());
        QVERIFY(!valid_ggml(model));
    }

    void ocr_without_visual_model() {
        if (!qEnvironmentVariableIsSet("FORADECK_TEST_OCR"))
            QSKIP("Set FORADECK_TEST_OCR to exercise a local OCR engine.");
        QVERIFY(content_ocr::available());
        QTemporaryDir directory(QDir::current().filePath("text-image-XXXXXX"));
        QVERIFY(directory.isValid());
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
        files.configure(file_search_mode::basic, {}, {}, options);
        QTRY_VERIFY_WITH_TIMEOUT(files.analysis_progress().ready + files.analysis_progress().skipped > 0, 30000);
        QCOMPARE(files.analysis_progress().ready, 1);
        const auto hits = find_files(files, "LNK2019");
        QCOMPARE(hits.value(0).name, QString("004.png"));
        QVERIFY(hits.front().excerpt.contains("LNK2019"));
        QCOMPARE(find_files(files, "today *.png", 1, file_search_target::ocr).value(0).name, QString("004.png"));
        QVERIFY(find_files(files, "*.png", 1, file_search_target::documents).isEmpty());
        options.features.ocr = false;
        files.configure(file_search_mode::basic, {}, {}, options);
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
            files.configure(file_search_mode::basic, {}, {}, {true, {root}});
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
        files.configure(file_search_mode::basic, {}, {}, {true, {root}});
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

    void moments_are_grouped_and_resume_after_interruption_data() {
        QTest::addColumn<int>("frame_count");
        QTest::addColumn<bool>("pause_before_speech");
        QTest::newRow("before-speech") << 4 << true;
        QTest::newRow("during-speech") << 4 << false;
        QTest::newRow("frame-limit") << content_video::frame_limit << false;
    }

    void moments_are_grouped_and_resume_after_interruption() {
        QFETCH(int, frame_count);
        QFETCH(bool, pause_before_speech);
        QTemporaryDir directory(QDir::current().filePath("scene-check-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("clips");
        QVERIFY(QDir().mkpath(root));
        QVERIFY(write_file(root + "/000.mp4", "test fixture for controlled decoder"));
        FileManager files(directory.filePath("profile"));
        QSignalSpy indexed(&files, &FileManager::index_refreshed);
        files.configure(file_search_mode::basic, {}, {}, {true, {root}, true});
        QTRY_VERIFY_WITH_TIMEOUT(!indexed.isEmpty(), 20000);
        auto scope = files.analysis_scope();
        bool stop = false;
        int decoder_calls = 0;
        int speech_calls = 0;
        scope.features.speech_model = directory.filePath("fixture-model");
        QVector<float> vector(ContentWorker::dimensions);
        vector[0] = 1;
        const auto encode = [&](const QString &, QVector<content_index::frame> &partial) {
            ++decoder_calls;
            if (partial.isEmpty()) {
                partial.append({1000, vector});
                stop = true;
                return QVector<content_index::frame>{};
            }
            partial += QVector<content_index::frame>{{4500, vector}, {20000, vector}, {40000, vector}};
            while (partial.size() < frame_count)
                partial.append({partial.constLast().milliseconds + 5000, vector});
            stop = pause_before_speech;
            return std::exchange(partial, {});
        };
        const auto transcribe = [&](const QString &, const QString &, const content_index::cancellation &,
                                    QVector<content_speech::segment> &segments) {
            ++speech_calls;
            if (!pause_before_speech && speech_calls == 1) {
                stop = true;
                return false;
            }
            segments = {{0, 1000, "subsystem log"}, {2000, 3000, "system log"}};
            return true;
        };
        const auto update = [&] {
            return content_index::detail::refresh_with_speech(
                scope, {}, [&] { return stop; }, [](auto) {}, encode, {}, transcribe);
        };
        scope.features.quota_bytes = 1;
        QVERIFY(update().quota_reached);
        scope.features.quota_bytes = content_features{}.quota_bytes;
        QCOMPARE(update().ready, 0);
        QVERIFY(stop);
        stop = false;
        QCOMPARE(update().ready, 0);
        QVERIFY(stop);
        QCOMPARE(decoder_calls, 2);
        QCOMPARE(speech_calls, pause_before_speech ? 0 : 1);
        stop = false;
        QCOMPARE(update().ready, 1);
        QCOMPARE(decoder_calls, 2);
        QCOMPARE(speech_calls, pause_before_speech ? 1 : 2);
        const auto spoken = content_index::find(
            scope, {}, 0.5f, 1, [](auto &) { return true; }, [] { return false; }, "\"system log\"");
        QCOMPARE(spoken.value(0).speech_ms, 2000);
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
        QVERIFY(write_archive_fixture(root + "/006.docx", "word/document.xml",
                                      QStringLiteral("<w:document xmlns:w='urn:test'><w:body><w:p><w:r><w:t>Договор на"
                                                     "</w:t></w:r><w:r><w:t xml:space='preserve'> </w:t></w:r>"
                                                     "<w:r><w:t>поставку</w:t></w:r></w:p></w:body></w:document>")
                                          .toUtf8()));
        QVERIFY(write_archive_fixture(root + "/007.odt", "content.xml",
                                      "<doc xmlns:t='urn:test'><t:p>Beach holiday</t:p></doc>"));
        QVERIFY(write_archive_fixture(
            root + "/008.xlsx",
            {{"xl/sharedStrings.xml", "<sst><si><t>hiddenmarker</t></si>"
                                      "<si><r><t>Quarterly </t></r><r><t>revenue</t></r></si></sst>"},
             {"xl/worksheets/sheet1.xml", "<worksheet><sheetData><row><c t='inlineStr'><is><t>Budget</t>"
                                          "</is></c><c t='b'><v>1</v></c></row></sheetData></worksheet>"},
             {"xl/worksheets/sheet2.xml", "<worksheet><sheetData><row><c t='s'><v>1</v></c>"
                                          "<c><f>hiddenmarker</f><v>761</v></c><c t='s'><v>1</v></c>"
                                          "</row></sheetData></worksheet>"},
             {"xl/workbook.xml", "<workbook xmlns:r='urn:test'><sheets><sheet r:id='B'/>"
                                 "<sheet r:id='A'/></sheets></workbook>"},
             {"xl/_rels/workbook.xml.rels", "<Relationships>"
                                            "<Relationship Id='A' Target='worksheets/sheet1.xml'/>"
                                            "<Relationship Id='B' Target='/xl/worksheets/sheet2.xml'/>"
                                            "</Relationships>"}}));
        QCOMPARE(content_documents::extract(root + "/008.xlsx", [] { return false; }).trimmed(),
                 QString("Quarterly revenue\n761\nQuarterly revenue\nBudget\nTRUE"));
        QVERIFY(write_archive_fixture(root + "/009.pptx", "ppt/slides/slide2.xml",
                                      "<s><p><r><t>Festival schedule</t></r></p></s>"));
        QVERIFY(write_file(root + "/010.pdf", search_test_pdf("(Infrared orchard) Tj")));
        QVERIFY(write_file(root + "/011.rtf",
                           R"({\rtf1\ansi\ansicpg1251 Green garden\par \uc1\u1042\'c2\u1077\'e5\u1095\'f7\u1077\'e5)"
                           R"(\u1088\'f0\par \'a8\'b8 \v hiddenmarker\v0 visible})"));
        QVERIFY(
            content_documents::extract(root + "/011.rtf", [] { return false; }).contains(QStringLiteral("Ёё visible")));
        QVERIFY(write_archive_fixture(
            root + "/012.epub", "OEBPS/chapter.xhtml",
            "<html><body><p><em>Chapter</em> <b>twelve</b></p><script>hiddenmarker</script></body></html>"));
        QVERIFY(write_archive_fixture(root + "/013.xlsx",
                                      {{"xl/sharedStrings.xml", "<sst><si><t>previousparser</t></si></sst>"},
                                       {"xl/worksheets/sheet1.xml", "<worksheet><sheetData/></worksheet>"}}));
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
        files.configure(file_search_mode::basic, {}, {}, {true, {root}});
        QTRY_VERIFY_WITH_TIMEOUT(!indexed.isEmpty(), 30000);
        QVERIFY(!files.models()->installed());
        QVERIFY(files.content_available());
        QTRY_COMPARE_WITH_TIMEOUT(files.analysis_progress().ready, 13, 15000);
        files.pause_content(true);
        auto scope = files.analysis_scope();
        const auto cache = directory.filePath("profile/content-index.sqlite").toUtf8();
        const auto edit_cache = [&](const char *sql) {
            sqlite3 *raw = nullptr;
            const auto code = sqlite3_open_v2(cache.constData(), &raw, SQLITE_OPEN_READWRITE, nullptr);
            std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
            QCOMPARE(code, SQLITE_OK);
            foradeck::sqlite_execute(raw, sql);
        };
        const auto count_old_rows = [&]() -> qint64 {
            sqlite3 *raw = nullptr;
            const auto code = sqlite3_open_v2(cache.constData(), &raw, SQLITE_OPEN_READONLY, nullptr);
            std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, sqlite3_close);
            if (code != SQLITE_OK)
                return -1;
            foradeck::SqliteStatement rows(raw,
                                           "SELECT count(*) FROM documents WHERE documents MATCH 'previousparser'");
            return rows.next() ? rows.number(0) : -1;
        };
        // A paused old cache must withhold stale text from both search and follow-up document reads.
        const auto workbook = find_files(files, "quarterly revenue").value(0);
        QVERIFY(!content_index::document_text(scope, workbook).isEmpty());
        edit_cache("INSERT OR REPLACE INTO documents(rowid,body) SELECT item,'previousparser' FROM document_parsers;"
                   "DROP TRIGGER discard_document_parser; DROP TABLE document_parsers;");
        QCOMPARE(count_old_rows(), 5);
        QVERIFY(find_files(files, "previousparser").isEmpty());
        QVERIFY(content_index::document_text(scope, workbook).isEmpty());
        edit_cache("CREATE TABLE document_parsers(item INTEGER PRIMARY KEY,version INTEGER NOT NULL);"
                   "CREATE TRIGGER busy BEFORE INSERT ON document_parsers BEGIN SELECT RAISE(ABORT,'busy'); END;");
        const auto refresh = [&] { return content_index::refresh(scope, {}, [] { return false; }, [](auto) {}); };
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, refresh());
        QCOMPARE(count_old_rows(), 5);
        QVERIFY(find_files(files, "previousparser").isEmpty());
        // DELETE leaves space that an update can reuse even when the file is larger than the quota.
        edit_cache("DROP TRIGGER busy; CREATE TABLE obsolete(body BLOB);"
                   "INSERT INTO obsolete VALUES(zeroblob(1048576)); DROP TABLE obsolete;");
        scope.features.quota_bytes = content_index::bytes_used(scope.database) - 512 * 1024;
        QVERIFY(scope.features.quota_bytes > 0);
        const auto updated = refresh();
        QVERIFY(!updated.quota_reached);
        QCOMPARE(updated.ready, 13);
        QCOMPARE(updated.reused, 8);
        QCOMPARE(refresh().reused, 13);
        QCOMPARE(count_old_rows(), 0);
        QVERIFY(content_index::document_text(scope, workbook).contains("Quarterly revenue"));
        QVERIFY(find_files(files, "previousparser").isEmpty());
        // Make the first FTS step expensive but keep the fixture's file count and disk probes unchanged.
        edit_cache("WITH RECURSIVE seq(id) AS (SELECT 1 UNION ALL SELECT id+1 FROM seq WHERE id<4096) "
                   "INSERT INTO documents(rowid,body) SELECT -id,'purple' FROM seq;");
        int polls = 0;
        int candidates = 0;
        const auto interrupted = content_index::find(
            scope, {}, 0, 10,
            [&](file_match &) {
                ++candidates;
                return true;
            },
            [&] { return ++polls >= 3; }, "purple");
        QVERIFY(interrupted.isEmpty());
        QVERIFY(polls >= 3);
        QCOMPARE(candidates, 0);
        QCOMPARE(find_files(files, "purple").value(0).name, QString("002.md"));
        edit_cache("DELETE FROM documents WHERE rowid<0;");
        files.pause_content(false);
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
        QCOMPARE(find_files(files, "761 .xlsx").value(0).name, QString("008.xlsx"));
        QCOMPARE(find_files(files, "\"chapter twelve\"").value(0).name, QString("012.epub"));
        QCOMPARE(find_files(files, QStringLiteral("\"Договор на поставку\"")).value(0).name, QString("006.docx"));
        QCOMPARE(find_files(files, "\"red orchard\"").value(0).text_position, 2);
        const auto lemon = find_files(files, "Lemon orchard").value(0);
        QCOMPARE(lemon.text_position, 3);
        QVERIFY(lemon.excerpt.contains("Lemon orchard"));
        QVERIFY(!lemon.context.contains("Red"));
        const auto log = find_files(files, "system log").value(0);
        QCOMPARE(log.text_position, 7);
        QCOMPARE(find_files(files, "\"system log\"").value(0).text_position, 7);
        QCOMPARE(log.highlights.size(), 1);
        const auto [start, length] = log.highlights.first();
        QCOMPARE(log.context.mid(start, length), QString("System log"));
        QCOMPARE(find_files(files, "purple log").value(0).text_position, 1);
        QVERIFY(find_files(files, "\"purple log\"").isEmpty());
        const auto repeated = QString("purple ").repeated(32);
        QCOMPARE(find_files(files, repeated + "log").value(0).name, QString("002.md"));
        QVERIFY(find_files(files, repeated + "notpresent").isEmpty());
        const auto padded = QString("purple") + QString(510, ',');
        QCOMPARE(find_files(files, padded + "log").value(0).name, QString("002.md"));
        QVERIFY(find_files(files, padded + "notpresent").isEmpty());
        QCOMPARE(find_files(files, QStringLiteral("Казань")).value(0).text_position, 2);
        QCOMPARE(find_files(files, QStringLiteral("поставку")).value(0).text_position, 1);
        QVERIFY(find_files(files, QStringLiteral("\"поездки План\"")).isEmpty());
        QCOMPARE(find_files(files, QStringLiteral("\"План поездки\"")).value(0).name, QString("001.txt"));
        QVERIFY(find_files(files, "\"purple words\"").isEmpty());
        QVERIFY(find_files(files, "\"foo bar cpp\"").isEmpty());
        QCOMPARE(find_files(files, "foo_bar.cpp").value(0).name, QString("002.md"));
        QCOMPARE(FileManager::content_phrase("Foo_Bar.CPP #work"), QString("Foo_Bar.CPP"));
        QCOMPARE(find_files(files, "Foo_Bar.CPP", 1, file_search_target::documents).value(0).name, QString("002.md"));
        QVERIFY(find_files(files, "foo_bar.h").isEmpty());
        QVERIFY(find_files(files, "foo_bar .cpp").isEmpty());
        QVERIFY(find_files(files, "foo_bar.cpp #work").isEmpty());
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
        files.configure(file_search_mode::basic, {}, {}, {true, {root}});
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
        files.configure(file_search_mode::basic, {}, {}, {true, {root}});
        QTRY_COMPARE_WITH_TIMEOUT(files.analysis_progress().ready, 2, 30000);
        QCOMPARE(find_files(files, "unusual document words").value(0).name, QString("073.txt"));
        QVERIFY(!files.models()->installed());
        QVERIFY(!files.models()->error().isEmpty());
        QCOMPARE(find_files(files, "unusual document words").value(0).name, QString("073.txt"));
    }
};
QTEST_MAIN(ContentFormatsTest)
#include "content_formats_test.moc"
