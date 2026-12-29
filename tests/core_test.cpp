#include <algorithm>
#include <limits>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QLockFile>
#include <QSaveFile>
#include <QScopeGuard>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QTranslator>
#include <QtTest>

#include "Application.h"
#include "Database.h"
#include "FileQuery.h"
#include "LaunchIdentity.h"
#include "Manager.h"
#include "PathHelpers.h"
#include "ProfileBackup.h"
#include "ProfileSchema.h"
#include "ProfileSettings.h"
#include "SearchQuery.h"
#include "SqliteHelpers.h"

class CoreTest : public QObject {
    Q_OBJECT
    static Heartbeat::process_snapshot no_processes(const QVector<app_record> &, bool, bool) { return {}; }

    static app_record record() {
        app_record result;
        result.name = "Test application";
        result.path = QCoreApplication::applicationFilePath();
        result.target_kind = "executable";
        result.tags = {"work", "тест"};
        result.aliases = {"test alias"};
        result.favorite = true;
        result.default_launch_profile = "profile:Default";
        return result;
    }

    static void seed_recovery_profile(const QString &database_path, const QString &settings_path, const QString &name) {
        Database database(database_path);
        auto application = record();
        application.name = name;
        const auto application_id = database.save_application(application);
        database.save_scenario({0, "Recovery scenario", {{application_id, 250, true, {}}}});
        workspace_item ordinary;
        ordinary.application_id = application_id;
        ordinary.placement = workspace_placement{"primary", {0.1, 0.2, 0.5, 0.7}, true};
        workspace_item browser;
        browser.application_id = application_id;
        browser.launch_profile = "profile:Work";
        browser.reuse_existing = false;
        browser.browser_set = workspace_browser_set{true, {"https://example.org/b", "https://example.org/a"}};
        database.save_workspace({0, "Recovery workspace", {ordinary, browser}});
        QSettings settings(settings_path, QSettings::IniFormat);
        settings.setValue("fixture", name);
        settings.sync();
        QCOMPARE(settings.status(), QSettings::NoError);
    }

    static void check_recovery_profile(const QString &path, const QString &name) {
        Database database(path);
        const auto snapshot = database.read();
        QCOMPARE(snapshot.applications.size(), 1);
        QCOMPARE(snapshot.applications.front().id, 1);
        QCOMPARE(snapshot.applications.front().name, name);
        QCOMPARE(snapshot.scenarios.size(), 1);
        QCOMPARE(snapshot.scenarios.front().id, 1);
        QCOMPARE(snapshot.scenarios.front().steps.size(), 1);
        QCOMPARE(snapshot.scenarios.front().steps.front().application_id, 1);
        QCOMPARE(snapshot.workspaces.size(), 1);
        QCOMPARE(snapshot.workspaces.front().id, 1);
        const auto &items = snapshot.workspaces.front().items;
        QCOMPARE(items.size(), 2);
        QCOMPARE(items[0].id, 1);
        QCOMPARE(items[0].application_id, 1);
        QVERIFY(items[0].placement.has_value());
        QVERIFY(!items[0].browser_set.has_value());
        QCOMPARE(items[1].id, 2);
        QCOMPARE(items[1].application_id, 1);
        QCOMPARE(items[1].launch_profile, QString("profile:Work"));
        const workspace_browser_set expected_set{true, {"https://example.org/b", "https://example.org/a"}};
        QCOMPARE(items[1].browser_set, expected_set);
        foradeck::validate_profile(database.get_connection());
        foradeck::SqliteStatement integrity(database.get_connection(), "PRAGMA integrity_check;");
        QVERIFY(integrity.next());
        QCOMPARE(integrity.qtext(0), QString("ok"));
        QVERIFY(!integrity.next());
    }

private slots:
    void file_filter_grammar_preserves_phrases_and_offsets() {
        using namespace search_query;
        const QString query = "video:  size:>500mb  поездка на море   #work";
        const auto plan = parse_file_expression(query);
        QVERIFY(plan.valid());
        QCOMPARE(plan.branches.size(), 1);
        QCOMPARE(plan.branches.first().text, QString("поездка на море"));
        QCOMPARE(plan.filters.size(), 3);
        QCOMPARE(plan.filters[1].span.text(query), QString("size:>500mb"));
        QCOMPARE(plan.filters[1].minimum, 500000001LL);
        QCOMPARE(plan.without_filter(plan.filters[1].span.start), QString("video:  поездка на море   #work"));
        QCOMPARE(plan.without_filters(), QString("поездка на море"));
        QCOMPARE(plan.with_filter("VIDEO:"), query);
        const auto literal = parse_file_expression("ext:txt \"Order #452 OR dc:today\" -#draft");
        QCOMPARE(literal.branches.size(), 1);
        QCOMPARE(literal.branches.first().text, QString("\"Order #452 OR dc:today\""));
        QCOMPARE(literal.filters.size(), 2);
        QVERIFY(literal.filters.last().negated);
        const QString escaped = "\"Order \\\"#452 yesterday\\\"\" #work";
        const auto quoted = parse_file_expression(escaped);
        QCOMPARE(quoted.filters.size(), 1);
        QCOMPARE(quoted.branches.first().text, QString("\"Order \\\"#452 yesterday\\\"\""));
        QVERIFY(!parse_file_period(escaped).active());
        QCOMPARE(parse_file_expression("part:one laboratory").branches.first().text, QString("part:one laboratory"));
        QCOMPARE(parse_file_expression("AUDIO: OR (video: AND NOT empty:)").branches.size(), 2);
        QCOMPARE(parse_file_expression("video: OR audio:").with_filter("size:>1GB"),
                 QString("(video: OR audio:) AND size:>1GB"));
        QVERIFY(parse_file_expression("size:<1MB size:>=1MB").conflicting());
        QVERIFY(parse_file_expression("video: ext:pdf").conflicting());
        QVERIFY(parse_file_expression("dm:today dm:yesterday").conflicting());
        QVERIFY(parse_file_expression("path:/tmp/a path:/tmp/another").conflicting());
        QVERIFY(parse_file_expression("#work -#Work").conflicting());
        QCOMPARE(parse_file_expression("ext:txt;docx").with_filter("ext:DOCX;TXT"), QString("ext:txt;docx"));
        QVERIFY(!parse_file_expression("video: ext:pdf OR audio:").conflicting());
        QCOMPARE(rewrite_file_tag("(#work OR #home) AND \"Order #work\"", "work", "office"),
                 QString("(#office OR #home) AND \"Order #work\""));
        QCOMPARE(rewrite_file_tag("(#work OR #home) AND NOT #work", "work", {}), QString("(#home)"));
    }

    void file_filter_negation_respects_literals_and_intersections() {
        using namespace search_query;
        const auto quoted = parse_file_expression("NOT \"Order \\\"#452\\\"\"");
        QVERIFY(quoted.valid());
        QCOMPARE(quoted.branches.first().conditions.first().value, QString("Order \"#452\""));
        for (const auto &query :
             QStringList{"video: NOT video:", "ext:cpp;h NOT ext:cpp NOT ext:h",
                         "ext:mp4 NOT video:", "size:>5GB NOT size:>=1GB",
                         "empty: NOT empty:", "path:/tmp/docs NOT path:/tmp", "dm:today NOT dm:today",
                         "NOT (audio: OR video:) video:", "duplicate: NOT duplicate:", "NOT (size:<=1GB OR size:>1GB)"})
            QVERIFY2(parse_file_expression(query).conflicting(), qPrintable(query));
        for (const auto &query :
             QStringList{"video: NOT video: OR audio:", "ext:cpp;h NOT ext:cpp",
                         "ext:mp4;txt NOT video:", "size:>=1GB NOT size:>1GB", "path:/tmp/docs NOT path:/tmp/doc",
                         "dm:today NOT dc:today", "NOT (size:<1GB OR size:>1GB)"})
            QVERIFY2(!parse_file_expression(query).conflicting(), qPrintable(query));
    }

    void filter_hints_keep_the_existing_value_and_literal_names() {
        using namespace search_query;
        for (const auto &text : QStringList{"video:notes", "video.mp4", "size:1GB", "path:\"D:\\My Games\""})
            QVERIFY2(suggest_file_filter(text, 3).value.isEmpty(), qPrintable(text));
        QCOMPARE(suggest_file_filter("trip (vid OR audio:)", 9).value, QString("video:"));
    }

    void file_filter_syntax_rejects_bad_inputs_without_relaxing_search() {
        using namespace search_query;
        for (const auto &invalid : QStringList{
                 "()", "(video:", "audio: )", "ext:", "size:>5pb", "size:1..0", "path:relative", "path:\"unfinished",
                 "video: OR", "NOT", "dc:2024-02-30", "size:9223372036854775808", "size:>9223372036854775807",
                 "size:9223372036854775807GB", "size:0.1B", QString(18, '(') + "video:" + QString(18, ')'),
                 QString(32769, 'a'), "(a OR b) (c OR d) (e OR f) (g OR h) (i OR j)"}) {
            const auto plan = parse_file_expression(invalid);
            QVERIFY2(!plan.valid(), qPrintable(invalid));
            QVERIFY(plan.branches.isEmpty());
            QVERIFY(!plan.diagnostic().isEmpty());
            QVERIFY(plan.error_position >= 0 && plan.error_position <= invalid.size());
        }
        QCOMPARE(parse_file_expression("size:1.5GiB").filters.first().minimum, 1610612736LL);
        QCOMPARE(parse_file_expression("size:1,5GB").filters.first().minimum, 1500000000LL);
        QCOMPARE(parse_file_expression("size:9223372036854775807").filters.first().maximum,
                 std::numeric_limits<qint64>::max());
    }

    void initTestCase() { QCoreApplication::setApplicationVersion("0.7.0"); }
    void search_data() {
        QTest::addColumn<QString>("query");
        QTest::addColumn<QString>("name");
        QTest::addColumn<QStringList>("aliases");
        QTest::addColumn<bool>("matches");
        QTest::newRow("exact") << "Visual Studio Code" << "Visual Studio Code" << QStringList{} << true;
        QTest::newRow("prefix") << "vis" << "Visual Studio Code" << QStringList{} << true;
        QTest::newRow("alias") << "editor" << "Visual Studio Code" << QStringList{"editor"} << true;
        QTest::newRow("layout") << "мшыгфд" << "Visual Studio Code" << QStringList{} << true;
        QTest::newRow("abbreviation") << "vsc" << "Visual Studio Code" << QStringList{} << true;
        QTest::newRow("transpose") << "viusal" << "Visual Studio Code" << QStringList{} << true;
        QTest::newRow("typo") << "visuql" << "Visual Studio Code" << QStringList{} << true;
        QTest::newRow("terms") << "visual code" << "Visual Studio Code" << QStringList{} << true;
        QTest::newRow("unicode") << "редактор" << "Редактор текста" << QStringList{} << true;
        QTest::newRow("tag") << "#work" << "Visual Studio Code" << QStringList{} << true;
        QTest::newRow("excluded") << "-#work" << "Visual Studio Code" << QStringList{} << false;
        QTest::newRow("unknown") << "#unknown" << "Visual Studio Code" << QStringList{} << false;
        QTest::newRow("mixed-tags") << "code #work -#games" << "Visual Studio Code" << QStringList{} << true;
        QTest::newRow("missing-term") << "visual nonexistent" << "Visual Studio Code" << QStringList{} << false;
    }
    void search() {
        QFETCH(QString, query);
        QFETCH(QString, name);
        QFETCH(QStringList, aliases);
        QFETCH(bool, matches);
        QCOMPARE(SearchQuery(query).rank(name, "code", {"work"}, aliases) >= 0, matches);
    }

    void natural_file_requests_data() {
        QTest::addColumn<QString>("locale");
        QTest::newRow("Russian") << "ru_RU";
        QTest::newRow("English") << "en_US";
    }

    void natural_file_requests() {
        using namespace search_query;
        QFETCH(QString, locale);
        const QLocale previous;
        const auto restore = qScopeGuard([&] { QLocale::setDefault(previous); });
        QLocale::setDefault(QLocale(locale));
        // Local March 1 is still February 29 in UTC.
        const auto zone = QTimeZone::fromSecondsAheadOfUtc(3 * 3600);
        const QDateTime now(QDate(2024, 3, 1), QTime(0, 30), zone);
        const auto midnight = [&](QDate date) { return date.startOfDay(zone).toMSecsSinceEpoch(); };
        const auto check = [&](const QString &text, const QString &formal, const QString &remainder = {}) {
            const auto plan = parse_file_expression(text, now);
            const auto expected = parse_file_expression(formal, now);
            QVERIFY2(plan.valid(), qPrintable(text));
            QVERIFY2(expected.valid(), qPrintable(formal));
            QCOMPARE(plan.branches.size(), 1);
            QCOMPARE(plan.branches.first().text, remainder);
            QCOMPARE(plan.filters.size(), expected.filters.size());
            for (qsizetype i = 0; i < plan.filters.size(); ++i) {
                const auto &actual = plan.filters[i];
                const auto &reference = expected.filters[i];
                QCOMPARE(actual.field, reference.field);
                QCOMPARE(actual.negated, reference.negated);
                QCOMPARE(actual.minimum, reference.minimum);
                QCOMPARE(actual.maximum, reference.maximum);
                QCOMPARE(actual.period.field, reference.period.field);
                QCOMPARE(actual.period.from_ms, reference.period.from_ms);
                QCOMPARE(actual.period.until_ms, reference.period.until_ms);
                if (actual.field == file_field::tag)
                    QCOMPARE(actual.value, reference.value);
            }
        };
        check("Найди все видео больше пяти гигабайт", "video: size:>5GB");
        check("Документы, которые я изменял вчера", "document: dm:2024-02-29");
        check("Фотографии за декабрь", "picture: in December 2023");
        check("Все архивы старше года", "archive: older than one year");
        check("Видео за последний месяц, где мы обсуждали экзамены", "video: past month", "мы обсуждали экзамены");
        check("Videos larger than 5 GB from last week", "video: size:>5GB на прошлой неделе");
        check("video: вчера \"Order #452\" #work", "video: dm:2024-02-29 #work", "\"Order #452\"");
        check("Музыка не меньше трёх мегабайтов", "audio: size:>=3MB");
        check("Photos at most 1.5 MiB", "picture: size:<=1.5MiB");
        check("Documents I created yesterday", "document: dc:2024-02-29");
        check("не видео вчера", "NOT video: dm:2024-02-29");
        check("не вчера", "NOT dm:2024-02-29");

        const auto december = parse_file_period("за декабрь", now);
        QCOMPARE(december.from_ms, midnight(QDate(2023, 12, 1)));
        QCOMPARE(december.until_ms, midnight(QDate(2024, 1, 1)));
        const auto week = parse_file_period("from last week", now);
        QCOMPARE(week.from_ms, midnight(QDate(2024, 2, 19)));
        QCOMPARE(week.until_ms, midnight(QDate(2024, 2, 26)));
        const auto older = parse_file_period("старше года", now);
        const auto boundary = midnight(QDate(2023, 3, 1));
        QVERIFY(older.contains(boundary - 1, 0, 0));
        QVERIFY(!older.contains(boundary, 0, 0));
        QVERIFY(!older.contains(0, boundary - 1, 0));
    }

    void natural_file_requests_preserve_protected_and_ambiguous_words() {
        using namespace search_query;
        const QDateTime now(QDate(2024, 3, 1), QTime(12, 0), QTimeZone::utc());
        for (const auto &text :
             QStringList{"вчера.txt", "май", "май 2024", "video", "audio files", "видео больше пяти",
                         "больше 9223372036854775808 GB", "larger than five unknown", "photo larger than 5 GB *.txt",
                         "\"вчера май #видео больше пяти гигабайт\"", "\"last week \\\"over 5 GB\\\" #work\"",
                         "D:/архивы старше года", "/home/videos larger than 5 GB"}) {
            const auto plan = parse_file_expression(text, now);
            QVERIFY2(plan.valid(), qPrintable(text));
            QVERIFY2(plan.filters.isEmpty(), qPrintable(text));
            QCOMPARE(plan.branches.size(), 1);
            QCOMPARE(plan.branches.first().text, text);
        }
        const QString path = "path:\"D:/видео вчера больше 5 GB\"";
        const auto protected_terms = parse_file_expression(path + " #май -#вчера \"за последний месяц\"", now);
        QCOMPARE(protected_terms.filters.size(), 3);
        QCOMPARE(protected_terms.filters[0].field, file_field::path);
        QCOMPARE(protected_terms.filters[1].value, QString("май"));
        QCOMPARE(protected_terms.filters[2].value, QString("вчера"));
        QVERIFY(protected_terms.filters[2].negated);
        QCOMPARE(protected_terms.without_filters(), QString("\"за последний месяц\""));
    }

    void rolling_month_is_distinct_from_the_previous_calendar_month() {
        using namespace search_query;
        const auto zone = QTimeZone::utc();
        const QDateTime now(QDate(2024, 3, 31), QTime(18, 30, 12, 123), zone);
        const auto rolling = parse_file_period("за последний месяц", now);
        const auto start = QDateTime(QDate(2024, 2, 29), now.time(), zone).toMSecsSinceEpoch();
        QVERIFY(!rolling.contains(start - 1, 0, 0));
        QVERIFY(rolling.contains(start, 0, 0));
        QVERIFY(rolling.contains(now.toMSecsSinceEpoch(), 0, 0));
        QVERIFY(!rolling.contains(now.toMSecsSinceEpoch() + 1, 0, 0));
        const auto previous = parse_file_period("за прошлый месяц", now);
        QCOMPARE(previous.from_ms, QDate(2024, 2, 1).startOfDay(zone).toMSecsSinceEpoch());
        QCOMPARE(previous.until_ms, QDate(2024, 3, 1).startOfDay(zone).toMSecsSinceEpoch());
        QCOMPARE(parse_file_period("last month", now).from_ms, previous.from_ms);
        QCOMPARE(parse_file_period("in the past month", now).from_ms, rolling.from_ms);
        const QTimeZone berlin("Europe/Berlin");
        if (berlin.isValid()) {
            const auto local = parse_file_period("за последний месяц", QDateTime(now.date(), now.time(), berlin));
            QCOMPARE(local.from_ms, QDateTime(QDate(2024, 2, 29), now.time(), berlin).toMSecsSinceEpoch());
        }
    }

    void natural_file_dates() {
        using search_query::file_period;
        using search_query::parse_file_period;
        const QDateTime now(QDate(2026, 1, 7), QTime(10, 30), QTimeZone::utc());
        const auto midnight = [](const QDate date) { return date.startOfDay(QTimeZone::utc()).toMSecsSinceEpoch(); };
        const auto yesterday = parse_file_period("PDF ВЧЕРА #work", now);
        QCOMPARE(yesterday.terms, QString("PDF #work"));
        QCOMPARE(yesterday.field, file_period::source::modified);
        QCOMPARE(yesterday.from_ms, midnight(QDate(2026, 1, 6)));
        QCOMPARE(yesterday.until_ms, midnight(QDate(2026, 1, 7)));
        QCOMPARE(parse_file_period("за вчера", now).from_ms, yesterday.from_ms);
        QCOMPARE(parse_file_period("за сегодня", now).from_ms, yesterday.until_ms);
        QVERIFY(yesterday.contains(yesterday.from_ms, 0, 0));
        QVERIFY(!yesterday.contains(yesterday.until_ms, yesterday.from_ms, 0));
        const auto interval = parse_file_period("добавленные за 20 минут pdf", now);
        QCOMPARE(interval.terms, QString("pdf"));
        QCOMPARE(interval.field, file_period::source::added);
        QCOMPARE(interval.from_ms, now.addSecs(-1200).toMSecsSinceEpoch());
        QVERIFY(interval.contains(0, now.toMSecsSinceEpoch(), 0));
        QVERIFY(!interval.contains(0, now.addSecs(-1201).toMSecsSinceEpoch(), 0));
        const auto opened = parse_file_period("PNG открытые на прошлой неделе", now);
        QCOMPARE(opened.terms, QString("PNG"));
        QCOMPARE(opened.field, file_period::source::opened);
        QCOMPARE(opened.from_ms, midnight(QDate(2025, 12, 29)));
        QCOMPARE(opened.until_ms, midnight(QDate(2026, 1, 5)));
        QVERIFY(opened.contains(0, 0, opened.from_ms / 1000));
        QVERIFY(!opened.contains(0, 0, std::numeric_limits<qint64>::max()));
        QCOMPARE(parse_file_period("files last week", now).from_ms, opened.from_ms);
        QCOMPARE(parse_file_period("added in the last 20 minutes", now).from_ms, interval.from_ms);
        const auto october = parse_file_period("за октябрь отчёт .pdf", now);
        QCOMPARE(october.terms, QString("отчёт .pdf"));
        QCOMPARE(october.from_ms, midnight(QDate(2025, 10, 1)));
        QCOMPARE(october.until_ms, midnight(QDate(2025, 11, 1)));
        QCOMPARE(parse_file_period("in October", now).from_ms, october.from_ms);
        const auto leap = parse_file_period("в феврале 2024 года", now);
        QCOMPARE(leap.from_ms, midnight(QDate(2024, 2, 1)));
        QCOMPARE(leap.until_ms, midnight(QDate(2024, 3, 1)));
        for (const auto *literal : {"#вчера", "yesterday.txt", "\"на прошлой неделе\"", "/tmp/за октябрь",
                                    "отчёт за 2022 год", "за 0 минут", "за 99999999999999999 дней"}) {
            const auto period = parse_file_period(literal, now);
            QVERIFY2(!period.active(), literal);
            QCOMPARE(period.terms, QString::fromUtf8(literal));
        }
        const QTimeZone berlin("Europe/Berlin");
        if (berlin.isValid()) {
            const auto dst = parse_file_period("yesterday", QDateTime(QDate(2026, 3, 30), QTime(12, 0), berlin));
            QCOMPARE(dst.until_ms - dst.from_ms, 23 * 60 * 60 * 1000LL);
        }
    }

    void date_qualifiers_and_skipped_days() {
        using search_query::file_period;
        using search_query::parse_file_period;
        const QDateTime now(QDate(2026, 1, 2), QTime(10, 30), QTimeZone::utc());
        const auto midnight = [](QDate date) { return date.startOfDay(QTimeZone::utc()).toMSecsSinceEpoch(); };
        for (const auto &query :
             {"opened for last week txt", "opened in the last week txt", "opened in the previous week txt"}) {
            const auto period = parse_file_period(query, now);
            QCOMPARE(period.terms, QString("txt"));
            QCOMPARE(period.field, file_period::source::opened);
            QCOMPARE(period.from_ms, midnight(QDate(2025, 12, 22)));
            QCOMPARE(period.until_ms, midnight(QDate(2025, 12, 29)));
        }
        QCOMPARE(parse_file_period("for this week txt", now).from_ms, midnight(QDate(2025, 12, 29)));
        const auto month = parse_file_period("added in the last month .pdf", now);
        QCOMPARE(month.terms, QString(".pdf"));
        QCOMPARE(month.field, file_period::source::added);
        QCOMPARE(month.from_ms, midnight(QDate(2025, 12, 1)));
        QCOMPARE(month.until_ms, midnight(QDate(2026, 1, 1)));
        const auto duration = parse_file_period("opened for the last 20 minutes txt", now);
        QCOMPARE(duration.terms, QString("txt"));
        QCOMPARE(duration.field, file_period::source::opened);
        QCOMPARE(duration.from_ms, now.addSecs(-1200).toMSecsSinceEpoch());
        const QTimeZone berlin("Europe/Berlin");
        if (berlin.isValid()) {
            const auto fall = parse_file_period("вчера", QDateTime(QDate(2026, 10, 26), QTime(12, 0), berlin));
            QCOMPARE(fall.until_ms - fall.from_ms, 25 * 60 * 60 * 1000LL);
        }
        const QTimeZone apia("Pacific/Apia");
        if (apia.isValid() && !QDate(2011, 12, 30).startOfDay(apia).isValid()) {
            const QDateTime after(QDate(2011, 12, 31), QTime(12, 0), apia);
            const auto skipped = parse_file_period("вчера txt", after);
            QVERIFY(skipped.active());
            QCOMPARE(skipped.from_ms, QDate(2011, 12, 31).startOfDay(apia).toMSecsSinceEpoch());
            QCOMPARE(skipped.until_ms, skipped.from_ms);
            QVERIFY(!skipped.contains(skipped.from_ms - 1, 0, 0));
            QVERIFY(!skipped.contains(skipped.until_ms, 0, 0));
            const auto previous = parse_file_period("позавчера txt", after);
            QCOMPARE(previous.until_ms, skipped.from_ms);
            QCOMPARE(previous.until_ms - previous.from_ms, 24 * 60 * 60 * 1000LL);
            const auto filters = search_query::parse_file_expression("dm:2011-12-29 OR dc:2011-12-30", after);
            QVERIFY(filters.valid());
            QCOMPARE(filters.filters.first().period.until_ms, previous.until_ms);
            QCOMPARE(filters.filters.last().period.from_ms, skipped.from_ms);
            QCOMPARE(filters.filters.last().period.until_ms, skipped.until_ms);
        }
    }

    void quoted_order_numbers_are_not_tags() {
        const QString query = "txt yesterday \"Order #452 and -#work yesterday\" #work -#draft";
        const auto period = search_query::parse_file_period(query);
        QVERIFY(period.active());
        QCOMPARE(period.terms, QString("txt \"Order #452 and -#work yesterday\" #work -#draft"));
        QStringList tags;
        QCOMPARE(search_query::without_tags(period.terms, &tags).trimmed(),
                 QString("txt \"Order #452 and -#work yesterday\""));
        QCOMPARE(tags, QStringList({"#work", "-#draft"}));
        QCOMPARE(search_query::rewrite_tag(query, "work", "team"),
                 QString("txt yesterday \"Order #452 and -#work yesterday\" #team -#draft"));
        QCOMPARE(search_query::rewrite_tag(query, "452", "new"), query);
        const auto renamed = search_query::rewrite_tag("#work #flight вчера \"Заказ #452\" .txt", "work", "wo\"rk");
        QCOMPARE(search_query::rewrite_tag(renamed, "flight", "trip"),
                 QString("#wo\"rk #trip вчера \"Заказ #452\" .txt"));
        QCOMPARE(search_query::parse_file_period(renamed).terms, QString("#wo\"rk #flight \"Заказ #452\" .txt"));
        QCOMPARE(search_query::without_tags(renamed).trimmed(), QString("вчера \"Заказ #452\" .txt"));
        QCOMPARE(search_query::without_tags("-#wo\"rk *.txt #flight").trimmed(), QString("*.txt"));
        QVERIFY(SearchQuery(query).tag_hint({"work", "draft"}).isEmpty());
        QVERIFY(!SearchQuery("#").tag_hint({}).isEmpty());
        QVERIFY(!SearchQuery("-#").tag_hint({}).isEmpty());
        QVERIFY(!search_query::file_pattern("\"Close? Verify*\""));
        const auto mask = search_query::file_pattern("PDF report-??.txt");
        QVERIFY(mask && mask->match("PDF report-12.txt").hasMatch());
    }

    void exact_before_fuzzy() {
        const SearchQuery query("visual");
        const auto exact = query.rank("visual", "", {});
        const auto fuzzy = query.rank("visuql", "", {});
        QVERIFY(exact >= 0);
        QVERIFY(fuzzy >= 0);
        QVERIFY(exact < fuzzy);
        QCOMPARE(search_query::switch_layout("ghbdtn"), QString("привет"));
    }
    void availability_refresh_and_events() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto path = temporary.filePath("fixture.exe");
        const auto create_target = [&] {
            QFile target(path);
            if (!target.open(QIODevice::WriteOnly))
                return false;
            target.write("fixture");
            target.close();
            return target.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        };
        QVERIFY(create_target());
        Manager manager(QString{}, std::make_shared<std::atomic<quint64>>(0), no_processes);
        auto app = record();
        app.path = path;
        manager.catalog.applications = {app};
        manager.poll(true);
        QVERIFY(manager.catalog.applications.front().available);
        QVERIFY(QFile::remove(path));
        // Before directory events are delivered, the process-only pass retains availability.
        manager.poll();
        QVERIFY(manager.catalog.applications.front().available);
        manager.poll(true);
        QVERIFY(!manager.catalog.applications.front().available);
        QCOMPARE(manager.catalog.applications.size(), 1);
        QVERIFY(create_target());
        QTRY_VERIFY_WITH_TIMEOUT(([&] {
                                     manager.poll();
                                     return manager.catalog.applications.front().available;
                                 })(),
                                 3000);
        QCOMPARE(manager.catalog.applications.size(), 1);
    }
    void launch_identity() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        Database db(temporary.filePath("profile.db"));
        const auto executable = foradeck::utf8_path(record().path.toStdString());
        const auto id = foradeck::ensure_launch_configuration(db.get_connection(), executable);
        QCOMPARE(foradeck::ensure_launch_configuration(db.get_connection(), executable), id);
        QVERIFY(foradeck::ensure_launch_configuration(db.get_connection(), executable, "--test") != id);
        QVERIFY(foradeck::ensure_launch_configuration(db.get_connection(), executable, "",
                                                      temporary.path().toStdString()) != id);
        const auto base = foradeck::utf8_path(temporary.path().toStdString());
        QCOMPARE(foradeck::path_identity(base / "a" / ".." / "b", false), foradeck::path_identity(base / "b", false));
#ifdef Q_OS_WIN
        QCOMPARE(foradeck::path_identity(base / "B", false), foradeck::path_identity(base / "b", false));
#else
        QVERIFY(foradeck::path_identity(base / "B", false) != foradeck::path_identity(base / "b", false));
#endif
    }
    void changed_directory_binding_does_not_override_an_explicit_edit() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath("catalog.db");
        const auto first = directory.filePath("A");
        const auto second = directory.filePath("B");
        QVERIFY(QDir().mkpath(first));
        QVERIFY(QDir().mkpath(second));
        auto application = record();
        application.working_directory = first;
        {
            Database db(path);
            application.id = db.save_application(application);
            // Model a link now resolving to B while the saved canonical identity still names A.
            foradeck::SqliteStatement changed(db.get_connection(),
                                              "UPDATE launch_configuration SET working_directory=?");
            changed.bind(1, second);
            changed.next();
            QCOMPARE(db.read(false).applications.first().working_directory, second);
            QCOMPARE(db.save_application(application), application.id);
        }
        Database reopened(path);
        const auto applications = reopened.read(false).applications;
        QCOMPARE(applications.size(), 1);
        QCOMPARE(applications.first().id, application.id);
        QCOMPARE(applications.first().path, application.path);
        QCOMPARE(applications.first().working_directory, first);
    }

    void database_integrity() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        Database db(temporary.filePath("profile.db"));
        QCOMPARE(db.schema_version(), foradeck::profile_schema_version);
        auto app = record();
        const auto id = db.save_application(app);
        QCOMPARE(db.read().applications.size(), 1);
        QVERIFY_THROWS_EXCEPTION(std::exception, db.save_application(app));
        QCOMPARE(db.read().applications.size(), 1);
        const auto loaded = db.read().applications.front();
        QCOMPARE(loaded.id, id);
        QCOMPARE(loaded.tags, app.tags);
        QCOMPARE(loaded.aliases, app.aliases);
        QVERIFY(loaded.favorite);
        QVERIFY(sqlite3_exec(db.get_connection(), "INSERT INTO application_tags VALUES(999999,999999);", nullptr,
                             nullptr, nullptr) != SQLITE_OK);
        QVERIFY(sqlite3_exec(db.get_connection(), "INSERT INTO tags(name) VALUES('work');", nullptr, nullptr,
                             nullptr) != SQLITE_OK);
        foradeck::validate_profile(db.get_connection());
        auto invalid = app;
        invalid.name.clear();
        QVERIFY_THROWS_EXCEPTION(std::exception, db.import_records({app, invalid}));
        QCOMPARE(db.read().applications.size(), 1);
        foradeck::validate_profile(db.get_connection());
    }
    void virtual_folders_upgrade_and_exclusions() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath("v13.db");
        {
            Database previous(path);
            previous.save_filter({0, "Launchers", "#work", "library", {}, 3, Qt::DescendingOrder});
            foradeck::sqlite_execute(previous.get_connection(), "DROP TABLE file_collection; PRAGMA user_version=13;");
        }
        Database db(path);
        QCOMPARE(db.schema_version(), foradeck::profile_schema_version);
        const auto previous = db.read().filters;
        QCOMPARE(previous.size(), 1);
        QVERIFY(!previous.front().collection);
        QCOMPARE(previous.front().sort_order, Qt::DescendingOrder);
        QCOMPARE(previous.front().query, "#work");
        QCOMPARE(QDir(directory.path()).entryList({"v13.db.before-schema-v*.bak"}, QDir::Files).size(), 1);
        file_collection rule;
        rule.folder = normalized_path(directory.filePath("Downloads"));
        rule.extensions = {"docx", "pdf"};
        rule.excluded.insert(normalized_path(directory.filePath("Downloads/excluded.pdf")));
        rule.sort_mode = 6;
        rule.target = file_search_target::documents;
        QVERIFY(rule.accepts(directory.filePath("Downloads/bills/INVOICE.PDF")));
        QVERIFY(!rule.accepts(directory.filePath("Downloads-other/mistake.pdf")));
        QVERIFY(!rule.accepts(directory.filePath("Downloads/excluded.pdf")));
        QVERIFY(!rule.accepts(directory.filePath("Downloads/not-a-bill.png")));
        saved_filter record{0, "Счета", "452", "library", {}, 0, Qt::AscendingOrder, rule};
        for (const auto &text : QStringList{"~/", "#work ~/", " -#home #work $HOME", "#tag C:\\docs", "5+7"}) {
            auto invalid = record;
            invalid.query = text;
            QVERIFY_THROWS_EXCEPTION(std::invalid_argument, db.save_filter(invalid));
        }
        QVERIFY(file_collection::valid_query("2026*"));
        QVERIFY(file_collection::valid_query("#work 452"));
        db.save_filter(record);
        record.name = "Заказ 452";
        db.save_filter(record);
        auto filters = db.read().filters;
        QCOMPARE(filters.size(), 3);
        auto found = std::ranges::find(filters, record.name, &saved_filter::name);
        QVERIFY(found != filters.end());
        QVERIFY(found->collection && *found->collection == rule);
        found->collection->paused = true;
        db.save_filter(*found);
        QVERIFY(!found->collection->accepts(directory.filePath("Downloads/bills/INVOICE.PDF")));
        const auto paused = *found;
        found->name = "Bad options";
        found->collection->extensions.insert("../");
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument, db.save_filter(*found));
        const auto persisted = db.read().filters;
        const auto check = std::ranges::find(persisted, paused.id, &saved_filter::id);
        QVERIFY(check != persisted.cend());
        QCOMPARE(check->name, paused.name);
        QVERIFY(check->collection == paused.collection);
        db.remove_filter(paused.id);
        foradeck::validate_profile(db.get_connection());
        const auto remaining = db.read().filters;
        QCOMPARE(remaining.size(), 2);
        QVERIFY(remaining.back().collection && *remaining.back().collection == rule);
        foradeck::sqlite_execute(db.get_connection(), "UPDATE saved_filter SET query='#work ~/' "
                                                      "WHERE id IN (SELECT filter_id FROM file_collection);");
        QVERIFY_THROWS_EXCEPTION(std::exception, foradeck::validate_profile(db.get_connection()));
        foradeck::sqlite_execute(db.get_connection(), "UPDATE saved_filter SET query='452';");
        foradeck::validate_profile(db.get_connection());
        foradeck::sqlite_execute(db.get_connection(), "UPDATE file_collection SET options='{}';");
        QVERIFY_THROWS_EXCEPTION(std::exception, foradeck::validate_profile(db.get_connection()));
    }

    void migration_data() {
        QTest::addColumn<bool>("desktop");
        QTest::newRow("version-one") << false;
        QTest::newRow("unversioned-desktop") << true;
    }

    void migration() {
        QFETCH(bool, desktop);
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto path = temporary.filePath("old.db");
        sqlite3 *raw = nullptr;
        QCOMPARE(sqlite3_open(path.toUtf8().constData(), &raw), SQLITE_OK);
        std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)> connection(raw, sqlite3_close_v2);
        foradeck::sqlite_execute(raw, R"(
            PRAGMA foreign_keys=ON;
            CREATE TABLE applications(id INTEGER PRIMARY KEY AUTOINCREMENT,name TEXT NOT NULL,path TEXT);
            CREATE TABLE tags(id INTEGER PRIMARY KEY AUTOINCREMENT,name TEXT NOT NULL UNIQUE);
            CREATE TABLE application_tags(application_id INTEGER NOT NULL REFERENCES applications(id) ON DELETE CASCADE,
                tag_id INTEGER NOT NULL REFERENCES tags(id) ON DELETE CASCADE,PRIMARY KEY(application_id,tag_id));
            INSERT INTO tags VALUES(1,'legacy');
            PRAGMA user_version=1;
        )");
        {
            foradeck::SqliteStatement insert(raw, "INSERT INTO applications VALUES(1,'Legacy',?);");
            insert.bind(1, QCoreApplication::applicationFilePath());
            insert.next();
        }
        foradeck::sqlite_execute(raw, "INSERT INTO application_tags VALUES(1,1);");
        if (desktop)
            foradeck::sqlite_execute(raw, R"(
                CREATE TABLE desktop_application(
                    application_id INTEGER PRIMARY KEY REFERENCES applications(id) ON DELETE CASCADE,
                    arguments TEXT NOT NULL DEFAULT '',working_directory TEXT NOT NULL DEFAULT '',
                    favorite INTEGER NOT NULL DEFAULT 0,last_launch INTEGER NOT NULL DEFAULT 0);
                CREATE TABLE desktop_scenario(id INTEGER PRIMARY KEY AUTOINCREMENT,name TEXT NOT NULL);
                CREATE TABLE desktop_scenario_step(
                    scenario_id INTEGER NOT NULL REFERENCES desktop_scenario(id) ON DELETE CASCADE,
                    position INTEGER NOT NULL,application_id INTEGER NOT NULL REFERENCES applications(id) ON DELETE CASCADE,
                    delay_ms INTEGER NOT NULL,enabled INTEGER NOT NULL,PRIMARY KEY(scenario_id,position));
                INSERT INTO desktop_scenario VALUES(1,'Legacy launch');
                INSERT INTO desktop_scenario_step VALUES(1,0,1,0,1);
                PRAGMA user_version=0;
            )");
        connection.reset();
        Database migrated(path);
        QCOMPARE(migrated.schema_version(), foradeck::profile_schema_version);
        const auto apps = migrated.read().applications;
        QCOMPARE(apps.size(), 1);
        QCOMPARE(apps.front().name, QString("Legacy"));
        QCOMPARE(apps.front().tags, QStringList{"legacy"});
        const auto workspaces = migrated.read().workspaces;
        QCOMPARE(workspaces.size(), desktop ? 1 : 0);
        if (desktop) {
            QCOMPARE(workspaces.front().name, QString("Legacy launch"));
            QCOMPARE(workspaces.front().items.front().application_id, 1);
            QVERIFY(workspaces.front().items.front().launch_profile.isEmpty());
        }
        foradeck::validate_profile(migrated.get_connection());
    }
    void first_run_survives_upgrade_and_restart() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto path = temporary.filePath("profile.db");
        {
            Database fresh(path);
            QVERIFY(fresh.is_first_run());
            fresh.save_application(record());
            foradeck::sqlite_execute(fresh.get_connection(),
                                     "DROP TABLE file_collection; DROP TABLE workspace_condition; DROP TABLE "
                                     "profile_state; PRAGMA user_version=11;");
        }
        {
            Database upgraded(path);
            QCOMPARE(upgraded.read().applications.size(), 1);
            QVERIFY(upgraded.is_first_run());
            upgraded.complete_first_run();
        }
        QVERIFY(!Database(path).is_first_run());
    }
    void workspace_schema_upgrade() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto path = temporary.filePath("v9.db");
        {
            Database previous(path);
            foradeck::sqlite_execute(previous.get_connection(), R"(
                DROP TABLE file_collection; DROP TABLE workspace_condition;
                DROP TABLE profile_state;
                DROP TABLE IF EXISTS workspace_browser_set;
                DROP TABLE IF EXISTS workspace_window;
                DROP TABLE IF EXISTS workspace_item;
                DROP TABLE IF EXISTS workspace;
                PRAGMA user_version=9;
            )");
            const auto id = previous.save_application(record());
            previous.save_scenario({0, "Existing scenario", {{id, 0, true, {}}}});
        }
        Database current(path);
        QCOMPARE(current.schema_version(), foradeck::profile_schema_version);
        QCOMPARE(current.read().scenarios.size(), 1);
        QCOMPARE(current.read().workspaces.size(), 1);
        QCOMPARE(current.read().workspaces.front().name, QString("Existing scenario"));
        QCOMPARE(current.read().applications.size(), 1);
        const auto backups =
            QDir(temporary.path())
                .entryList({QString("v9.db.before-schema-v%1.*.bak").arg(foradeck::profile_schema_version)},
                           QDir::Files);
        QCOMPARE(backups.size(), 1);
        sqlite3 *raw = nullptr;
        QCOMPARE(sqlite3_open_v2(temporary.filePath(backups.front()).toUtf8().constData(), &raw, SQLITE_OPEN_READONLY,
                                 nullptr),
                 SQLITE_OK);
        const std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)> backup(raw, sqlite3_close_v2);
        QCOMPARE(foradeck::read_schema_version(raw), 9);
    }
    void migrate_compatible_scenarios_once() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath("v14.db");
        const auto prefix = QString(123, 'A');
        const auto long_name = prefix + QStringLiteral("\U0001f4c1xyz");
        const auto name = QStringLiteral("Re\u0301union");
        QVector<scenario_step> steps;
        qint64 shortcut_id = 0;
        {
            Database previous(path);
            const auto first = previous.save_application(record());
            auto other = record();
            other.name = "Second";
            other.arguments = "--other";
            const auto second = previous.save_application(other);
            workspace_item item;
            item.application_id = first;
            previous.save_workspace({0, "RÉUNION", {item}});
            previous.save_workspace({0, long_name, {item}});
            steps = {{second, 0, true, "profile:Work"}, {first, 0, false, "private"}, {second, 0, true, {}}};
            shortcut_id = previous.save_scenario({0, name, steps});
            previous.save_target_shortcut(true, shortcut_id, "Ctrl+Alt+9");
            previous.save_scenario({0, "réunion", {{first, 0, true, "configured"}}});
            previous.save_scenario({0, long_name, QVector<scenario_step>(32, {first, 0, true, "normal"})});
            previous.save_scenario({0, "Too many", QVector<scenario_step>(33, {second, 0, true, {}})});
            previous.save_scenario({0, "Delay", {{first, 0, true, {}}, {second, 1, true, {}}}});
            previous.save_scenario({0, "Disabled delay", {{first, 0, true, {}}, {second, 100, false, {}}}});
            previous.save_scenario({0, "Long profile", {{first, 0, true, "profile:" + QString(1024, 'x')}}});
            previous.save_scenario({0, "Invalid\nname", {{second, 0, true, {}}}});
            // Older library cards can contain longer display names than the editor permits.
            foradeck::SqliteStatement rename(previous.get_connection(), "UPDATE applications SET name=? WHERE id=?;");
            rename.bind(1, QString(254, 'A') + QStringLiteral("\n\U0001f4c1"));
            rename.bind(2, first);
            rename.next();
            foradeck::sqlite_execute(previous.get_connection(), "INSERT INTO desktop_scenario(name) VALUES('Empty');"
                                                                "PRAGMA user_version=14;");
        }
        QVector<workspace_record> retained;
        {
            Database upgraded(path);
            const auto snapshot = upgraded.read();
            QCOMPARE(snapshot.scenarios.size(), 9);
            QCOMPARE(snapshot.target_shortcuts.size(), 1);
            QVERIFY(snapshot.target_shortcuts.front().scenario);
            QCOMPARE(snapshot.target_shortcuts.front().target_id, shortcut_id);
            QCOMPARE(snapshot.target_shortcuts.front().sequence, QString("Ctrl+Alt+9"));
            const auto source = std::ranges::find(snapshot.scenarios, shortcut_id, &scenario_record::id);
            QVERIFY(source != snapshot.scenarios.end());
            QCOMPARE(source->steps, steps);
            const auto &workspaces = snapshot.workspaces;
            QCOMPARE(workspaces.size(), 5);
            const auto copy = std::ranges::find(workspaces, name + " (2)", &workspace_record::name);
            QVERIFY(copy != workspaces.end());
            QCOMPARE(copy->items.size(), steps.size());
            for (qsizetype i = 0; i < steps.size(); ++i) {
                QCOMPARE(copy->items[i].application_id, steps[i].application_id);
                QCOMPARE(copy->items[i].enabled, steps[i].enabled);
                QCOMPARE(copy->items[i].launch_profile, steps[i].launch_profile);
            }
            QCOMPARE(copy->items.first().display_name, QString("Second"));
            QCOMPARE(copy->items.at(1).display_name, QString(254, 'A'));
            const auto next = std::ranges::find(workspaces, QString("réunion (3)"), &workspace_record::name);
            QVERIFY(next != workspaces.end());
            QCOMPARE(next->items.first().launch_profile, QString("configured"));
            const auto large = std::ranges::find(workspaces, prefix + " (2)", &workspace_record::name);
            QVERIFY(large != workspaces.end());
            QCOMPARE(large->items.size(), 32);
            upgraded.remove_workspace(copy->id);
            retained = upgraded.read().workspaces;
        }
        Database reopened(path);
        QCOMPARE(reopened.read().workspaces, retained);
        foradeck::validate_profile(reopened.get_connection());
        QCOMPARE(QDir(directory.path()).entryList({"v14.db.before-schema-v*.bak"}, QDir::Files).size(), 1);
    }

    void restore_scenarios_from_older_backup() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath("source.db");
        const auto restored = directory.filePath("restored.db");
        const auto archive = directory.filePath("old.foradeckprofile");
        const auto settings = directory.filePath("settings.ini");
        {
            Database source(path);
            const auto app = source.save_application(record());
            source.save_scenario({0, "Ready", {{app, 0, true, {}}}});
            source.save_scenario({0, "Delayed", {{app, 500, true, {}}}});
        }
        ProfileBackup::create(archive, path, settings);
        {
            // Version 15 changes data only. Reproduce the old backup's matching manifest and schema version.
            Database older(archive);
            foradeck::sqlite_execute(older.get_connection(), "UPDATE _foradeck_profile_manifest SET schema_version=14;"
                                                             "PRAGMA user_version=14;");
        }
        const auto manifest = ProfileBackup::inspect(archive);
        QCOMPARE(manifest.schema_version, 14);
        QCOMPARE(manifest.counts.value("workspace"), 0);
        QCOMPARE(manifest.counts.value("desktop_scenario"), 2);
        ProfileBackup::restore(archive, restored, settings, manifest.fingerprint);
        QCOMPARE(ProfileBackup::inspect(archive).fingerprint, manifest.fingerprint);
        const auto snapshot = Database(restored).read();
        QCOMPARE(snapshot.scenarios.size(), 2);
        QCOMPARE(snapshot.workspaces.size(), 1);
        QCOMPARE(snapshot.workspaces.front().name, QString("Ready"));
    }

    void workspace_migration_rolls_back_on_table_collision() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto path = temporary.filePath("v9.db");
        qint64 application_id = 0;
        qint64 scenario_id = 0;
        {
            Database previous(path);
            application_id = previous.save_application(record());
            scenario_id = previous.save_scenario({0, "Existing scenario", {{application_id, 0, true, {}}}});
            foradeck::sqlite_execute(previous.get_connection(), R"(
                DROP TABLE file_collection; DROP TABLE workspace_condition;
                DROP TABLE profile_state;
                DROP TABLE workspace_browser_set;
                DROP TABLE workspace_window;
                DROP TABLE workspace_item;
                DROP TABLE workspace;
                CREATE TABLE workspace_item(legacy_marker TEXT);
                INSERT INTO workspace_item VALUES('original');
                PRAGMA user_version=9;
            )");
        }
        QString error;
        try {
            Database rejected(path);
        } catch (const std::runtime_error &failure) {
            error = QString::fromUtf8(failure.what());
        }
        QVERIFY2(error.contains("table workspace_item already exists"), qPrintable(error));
        const auto backups =
            QDir(temporary.path())
                .entryList({QString("v9.db.before-schema-v%1.*.bak").arg(foradeck::profile_schema_version)},
                           QDir::Files);
        QCOMPARE(backups.size(), 1);
        for (const auto &preserved : {path, temporary.filePath(backups.front())}) {
            sqlite3 *raw = nullptr;
            const auto open_result =
                sqlite3_open_v2(preserved.toUtf8().constData(), &raw, SQLITE_OPEN_READONLY, nullptr);
            const std::unique_ptr<sqlite3, decltype(&sqlite3_close_v2)> connection(raw, sqlite3_close_v2);
            QCOMPARE(open_result, SQLITE_OK);
            QCOMPARE(foradeck::read_schema_version(raw), 9);
            foradeck::SqliteStatement integrity(raw, "PRAGMA integrity_check;");
            QVERIFY(integrity.next());
            QCOMPARE(integrity.qtext(0), QString("ok"));
            QVERIFY(!integrity.next());
            foradeck::SqliteStatement marker(raw, "SELECT legacy_marker FROM workspace_item;");
            QVERIFY(marker.next());
            QCOMPARE(marker.qtext(0), QString("original"));
            foradeck::SqliteStatement rolled_back(raw, "SELECT 1 FROM sqlite_master WHERE name='workspace';");
            QVERIFY(!rolled_back.next());
            foradeck::SqliteStatement linked(raw, R"(
                SELECT s.id,a.id FROM desktop_scenario_step step
                JOIN desktop_scenario s ON s.id=step.scenario_id
                JOIN applications a ON a.id=step.application_id;
            )");
            QVERIFY(linked.next());
            QCOMPARE(linked.number(0), scenario_id);
            QCOMPARE(linked.number(1), application_id);
            QVERIFY(!linked.next());
        }
    }

    void workspace_persistence() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto path = temporary.filePath("profile.db");
        const auto archive = temporary.filePath("backup.foradeckprofile");
        const auto settings = temporary.filePath("settings.ini");
        workspace_record stored;
        {
            Database db(path);
            workspace_item app;
            app.application_id = db.save_application(record());
            app.placement = workspace_placement{"primary", {0.1, 0.2, 0.5, 0.7}, true};
            workspace_item url;
            url.kind = workspace_item_kind::url;
            url.target = "https://example.org/";
            const auto id = db.save_workspace({0, "Development", {app, url}});
            stored = db.read().workspaces.front();
            QCOMPARE(stored.id, id);
            const auto first = stored.items.front().id;
            std::swap(stored.items[0], stored.items[1]);
            QCOMPARE(db.save_workspace(stored), id);
            QCOMPARE(db.read().workspaces.front().items.back().id, first);

            auto broken = stored;
            broken.items.back().application_id = 999999;
            QVERIFY_THROWS_EXCEPTION(std::exception, db.save_workspace(broken));
            QCOMPARE(db.read().workspaces.front(), stored);
            QVERIFY_THROWS_EXCEPTION(std::exception, db.save_workspace({0, "development", {url}}));
            QVERIFY_THROWS_EXCEPTION(std::exception, db.save_workspace({0, "Empty", {}}));
            QVERIFY_THROWS_EXCEPTION(std::exception,
                                     db.save_workspace({0, "Too many", QVector<workspace_item>(33, url)}));
            url.target = "file:///etc/passwd";
            QVERIFY_THROWS_EXCEPTION(std::exception, db.save_workspace({0, "Bad URL", {url}}));
        }
        ProfileBackup::create(archive, path, settings);
        const auto manifest = ProfileBackup::inspect(archive);
        QCOMPARE(manifest.counts.value("workspace"), 1);
        QCOMPARE(manifest.counts.value("workspace_item"), 2);
        QCOMPARE(manifest.counts.value("workspace_window"), 1);
        {
            Database db(path);
            QCOMPARE(db.read().workspaces.front(), stored);
            db.remove_application(stored.items.back().application_id);
            const auto missing = db.read().workspaces.front().items.back();
            QCOMPARE(missing.application_id, 0);
            QCOMPARE(missing.display_name, record().name);
            QCOMPARE(missing.placement, stored.items.back().placement);
            db.remove_workspace(stored.id);
            QVERIFY(db.read().workspaces.isEmpty());
        }
        ProfileBackup::restore(archive, path, settings, manifest.fingerprint);
        QCOMPARE(Database(path).read().workspaces.front(), stored);
    }

    void browser_set_persistence() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto path = temporary.filePath("profile.db");
        const auto archive = temporary.filePath("backup.foradeckprofile");
        const auto settings = temporary.filePath("settings.ini");
        workspace_record snapshot;
        workspace_item browser;
        browser.launch_profile = "profile:Work";
        browser.reuse_existing = false;
        browser.browser_set = workspace_browser_set{true, {"https://example.org/b", "https://example.org/a?a=1"}};
        {
            Database db(path);
            browser.application_id = db.save_application(record());
            db.save_workspace({0, "Development", {browser}});
            snapshot = db.read().workspaces.front();
            QCOMPARE(snapshot.items.front().browser_set, browser.browser_set);
            QCOMPARE(snapshot.items.front().launch_profile, browser.launch_profile);
            auto invalid = snapshot;
            invalid.items.front().browser_set->urls.append("https://someone@example.org/");
            QVERIFY_THROWS_EXCEPTION(std::exception, db.save_workspace(invalid));
            QCOMPARE(db.read().workspaces.front(), snapshot);
        }
        ProfileBackup::create(archive, path, settings);
        const auto manifest = ProfileBackup::inspect(archive);
        QCOMPARE(manifest.counts.value("workspace_browser_set"), 1);
        {
            Database db(path);
            db.remove_application(browser.application_id);
            const auto missing = db.read().workspaces.front().items.front();
            QCOMPARE(missing.application_id, 0);
            QCOMPARE(missing.browser_set, browser.browser_set);
        }
        ProfileBackup::restore(archive, path, settings, manifest.fingerprint);
        QCOMPARE(Database(path).read().workspaces.front(), snapshot);
    }

    void migration_keeps_version_10_workspace_links() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto path = temporary.filePath("v10.db");
        workspace_item link;
        link.kind = workspace_item_kind::url;
        link.target = "https://@example.org/";
        {
            Database previous(path);
            previous.save_workspace({0, "Existing links", {link}});
            foradeck::sqlite_execute(previous.get_connection(), R"(
                DROP TABLE file_collection; DROP TABLE workspace_condition;
                DROP TABLE profile_state;
                DROP TABLE workspace_browser_set;
                PRAGMA user_version=10;
            )");
        }
        Database current(path);
        QCOMPARE(current.schema_version(), foradeck::profile_schema_version);
        QCOMPARE(current.read().workspaces.front().items.front().target, link.target);
    }
    void reject_future_and_corrupt() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto path = temporary.filePath("future.db");
        {
            Database db(path);
            foradeck::sqlite_execute(db.get_connection(), "PRAGMA user_version=999;");
        }
        QVERIFY_THROWS_EXCEPTION(std::exception, Database{path});
        sqlite3 *raw = nullptr;
        QCOMPARE(sqlite3_open(path.toUtf8().constData(), &raw), SQLITE_OK);
        QCOMPARE(foradeck::read_schema_version(raw), 999);
        sqlite3_close_v2(raw);
        QFile damaged(temporary.filePath("damaged.db"));
        QVERIFY(damaged.open(QIODevice::WriteOnly));
        damaged.write("not a database");
        damaged.close();
        QVERIFY_THROWS_EXCEPTION(std::exception, Database{damaged.fileName()});
    }
    void import_cancel_rescan_and_steam() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto path = temporary.filePath("profile.db");
        {
            Database db(path);
            auto steam = record();
            steam.name = "Steam fixture";
            steam.target_kind = "steam";
            steam.path = "570";
            steam.default_launch_profile.clear();
            steam.installation_directory = temporary.filePath("offline steam library");
            const auto imported = db.import_records({record(), steam});
            QCOMPARE(imported.added, 2);
            QCOMPARE(db.import_records({record(), steam}).duplicates, 2);
            discovery_control control;
            auto extra = record();
            extra.arguments = "--new-configuration";
            QVERIFY_THROWS_EXCEPTION(DiscoveryCancelled,
                                     db.import_records({extra, record()}, &control, [&](qsizetype, qsizetype) {
                                         control.phase.store(discovery_phase::cancelling);
                                     }));
            QCOMPARE(db.read().applications.size(), 2);
            foradeck::validate_profile(db.get_connection());
        }
        Database reopened(path);
        const auto applications = reopened.read().applications;
        QCOMPARE(applications.size(), 2);
        const auto steam = std::ranges::find(applications, QString("steam"), &app_record::target_kind);
        QVERIFY(steam != applications.end());
        QCOMPARE(steam->path, QString("570"));
        QCOMPARE(steam->installation_directory, temporary.filePath("offline steam library"));
        const auto executable = std::ranges::find(applications, QString("executable"), &app_record::target_kind);
        QVERIFY(executable != applications.end());
        QCOMPARE(executable->default_launch_profile, QString("profile:Default"));
    }
    void manual_steam_app_id_resolves_before_launch_and_survives_rescan() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto installed = directory.filePath("steamapps/common/Fixture");
        QVERIFY(QDir().mkpath(installed));
        QFile manifest(directory.filePath("steamapps/appmanifest_42.acf"));
        QVERIFY(manifest.open(QIODevice::WriteOnly));
        QVERIFY(manifest.write(R"("AppState" { "appid" "42" "name" "Game" "installdir" "Fixture" "StateFlags" "4" })") >
                0);
        manifest.close();
        app_record game;
        game.name = "My game";
        game.path = "42";
        game.target_kind = "steam";
        auto unknown = game;
        unknown.name = "Unconfirmed";
        unknown.path = "43";
        const QStringList roots{directory.path()};
        QVERIFY(Application::resolve_steam_application(game, roots));
        QCOMPARE(game.name, QString("My game"));
        QCOMPARE(game.installation_directory, installed);
        QCOMPARE(game.discovery_source, manifest.fileName());
        QVERIFY(Application::target_available(game));
        QVERIFY(!Application::resolve_steam_application(unknown, roots));
        QVERIFY(!Application::target_available(unknown));
        QVERIFY(!Application::definitely_removed(unknown, {}, {}));

        Manager manager({}, std::make_shared<std::atomic<quint64>>(0), no_processes);
        manager.store = std::make_unique<Database>(directory.filePath("catalog.db"));
        const auto game_id = manager.store->save_application(game);
        manager.store->save_application(unknown);
        manager.refresh();
        QVector<app_record> launched;
        manager.launch_record(game_id, Application::launch_mode::launch, {}, {},
                              [&](const app_record &requested, Application::launch_mode) {
                                  launched.append(requested);
                                  return qint64{123};
                              });
        QCOMPARE(launched.size(), 1);
        QCOMPARE(launched.first().path, game.path);
        QVERIFY(Application::target_available(launched.first()));
        QSignalSpy previews(&manager, &Manager::inventory_ready);
        manager.review_inventory({{game}, {}, {}}, std::make_shared<discovery_control>(), true);
        QCOMPARE(previews.size(), 1);
        const auto preview = previews.takeFirst();
        QCOMPARE(preview.at(1).value<QVector<app_record>>().size(), 1);
        QVERIFY(preview.at(2).value<QVector<app_record>>().isEmpty());
        QVERIFY(preview.at(3).value<QVector<app_record>>().isEmpty());
        QCOMPARE(manager.store->read(false).applications.size(), 2);
    }
    void interrupted_restore_recovery_data() {
        QTest::addColumn<QString>("state");
        QTest::addColumn<bool>("block_replacement");
        QTest::addColumn<bool>("lock_held");
        QTest::newRow("prepared-database-replaced") << "prepared" << false << false;
        QTest::newRow("committed-cleanup-pending") << "committed" << false << false;
        QTest::newRow("prepared-file-replacement-blocked") << "prepared" << true << false;
        QTest::newRow("prepared-profile-busy") << "prepared" << false << true;
    }
    void interrupted_restore_recovery() {
        QFETCH(QString, state);
        QFETCH(bool, block_replacement);
        QFETCH(bool, lock_held);
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto path = temporary.filePath("profile.db");
        const auto settings_path = temporary.filePath("settings.ini");
        const auto source = temporary.filePath("source.db");
        const auto source_settings = temporary.filePath("source.ini");
        const auto archive = temporary.filePath("source.foradeckprofile");
        seed_recovery_profile(path, settings_path, "Original application");
        seed_recovery_profile(source, source_settings, "Replacement application");
        ProfileBackup::create(archive, source, source_settings);
        const auto manifest = ProfileBackup::inspect(archive);
        const QDir recovery(ProfileBackup::restore(archive, path, settings_path, manifest.fingerprint));
        const auto preserved_database = recovery.filePath("database.sqlite");
        const auto preserved_settings = recovery.filePath("settings.ini");
        const auto previous_snapshot = recovery.filePath("previous.foradeckprofile");
        QCOMPARE(ProfileBackup::inspect(previous_snapshot).counts.value("workspace_browser_set"), 1);
        check_recovery_profile(previous_snapshot, "Original application");
        QVERIFY(!QTest::currentTestFailed());

        if (state == "prepared" && !block_replacement) {
            // The profile database was replaced, but settings replacement did not run yet.
            QVERIFY(QFile::remove(settings_path));
            QVERIFY(QFile::copy(preserved_settings, settings_path));
        }
        QJsonArray files;
        for (const auto *name : {"database.sqlite", "database.sqlite-wal", "database.sqlite-shm",
                                 "database.sqlite-journal", "settings.ini"})
            files.append(QJsonObject{{"name", name}, {"existed", recovery.exists(name)}});
        const QJsonObject journal{{"version", 1},
                                  {"database_path", path},
                                  {"settings_path", settings_path},
                                  {"recovery_path", recovery.path()},
                                  {"state", state},
                                  {"files", files}};
        QFile journal_file(path + ".profile-restore.json");
        QVERIFY(journal_file.open(QIODevice::WriteOnly));
        const auto journal_bytes = QJsonDocument(journal).toJson();
        QCOMPARE(journal_file.write(journal_bytes), journal_bytes.size());
        journal_file.close();

        QLockFile lock(path + ".profile-restore.lock");
        if (lock_held) {
            QVERIFY(lock.tryLock(0));
            QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                     ProfileBackup::restore(archive, path, settings_path, manifest.fingerprint));
        }
        const auto blocked_file = path + "-wal";
        if (block_replacement)
            QVERIFY(QDir().mkdir(blocked_file));
        if (block_replacement || lock_held) {
            QString error;
            try {
                ProfileBackup::recover(path, settings_path);
            } catch (const std::runtime_error &failure) {
                error = QString::fromUtf8(failure.what());
            }
            QVERIFY(QFile::exists(journal_file.fileName()));
            check_recovery_profile(preserved_database, "Original application");
            QVERIFY(!QTest::currentTestFailed());
            QCOMPARE(QSettings(preserved_settings, QSettings::IniFormat).value("fixture").toString(),
                     QString("Original application"));
            if (block_replacement) {
                QVERIFY(QDir().rmdir(blocked_file));
                QVERIFY2(error.contains("Cannot remove profile file: " + blocked_file), qPrintable(error));
                QVERIFY2(error.contains(recovery.path()), qPrintable(error));
            } else {
                lock.unlock();
                QVERIFY2(error.contains("Another profile recovery operation is running"), qPrintable(error));
            }
            check_recovery_profile(path, "Replacement application");
            QVERIFY(!QTest::currentTestFailed());
        }

        const QString expected = state == "committed" ? "Replacement application" : "Original application";
        ProfileBackup::recover(path, settings_path);
        check_recovery_profile(path, expected);
        QVERIFY(!QTest::currentTestFailed());
        QCOMPARE(QSettings(settings_path, QSettings::IniFormat).value("fixture").toString(), expected);
        QVERIFY(!QFile::exists(journal_file.fileName()));
        ProfileBackup::recover(path, settings_path);
        check_recovery_profile(path, expected);
        QVERIFY(!QTest::currentTestFailed());
        QCOMPARE(QSettings(settings_path, QSettings::IniFormat).value("fixture").toString(), expected);
        QVERIFY(QFile::exists(previous_snapshot));
    }
    void restore_retries_after_settings_replacement_fails() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto path = temporary.filePath("profile.db");
        const auto settings_path = temporary.filePath("settings.ini");
        const auto source = temporary.filePath("source.db");
        const auto source_settings = temporary.filePath("source.ini");
        const auto archive = temporary.filePath("source.foradeckprofile");
        seed_recovery_profile(path, settings_path, "Original application");
        seed_recovery_profile(source, source_settings, "Replacement application");
        ProfileBackup::create(archive, source, source_settings);
        const auto manifest = ProfileBackup::inspect(archive);

        QString error;
        {
            QStringList attempts;
            const auto deny_settings = [&](QSaveFile &file) {
                attempts.append(file.fileName());
                return file.fileName() != settings_path && file.commit();
            };
            try {
                (void)ProfileBackup::restore(archive, path, settings_path, manifest.fingerprint, deny_settings);
            } catch (const std::runtime_error &failure) {
                error = QString::fromUtf8(failure.what());
            }
            QCOMPARE(attempts.count(settings_path), 2);
            QCOMPARE(attempts.count(path), 2);
            QCOMPARE(attempts.first(), path);
            QCOMPARE(attempts.last(), settings_path);
            QVERIFY2(error.contains("Cannot commit profile file: " + settings_path), qPrintable(error));
            QVERIFY2(error.contains("Rollback is incomplete:"), qPrintable(error));
            QVERIFY(QFile::exists(path + ".profile-restore.json"));
            check_recovery_profile(path, "Original application");
            QVERIFY(!QTest::currentTestFailed());
        }
        const QDir profile(temporary.path());
        const auto copies = profile.entryList({".foradeck-recovery-*"}, QDir::Dirs | QDir::Hidden);
        QCOMPARE(copies.size(), 1);
        const QDir recovery(profile.filePath(copies.front()));
        QVERIFY2(error.contains(recovery.path()), qPrintable(error));
        check_recovery_profile(recovery.filePath("database.sqlite"), "Original application");
        QVERIFY(!QTest::currentTestFailed());
        QVERIFY(QFile::exists(recovery.filePath("previous.foradeckprofile")));
        QCOMPARE(QSettings(recovery.filePath("settings.ini"), QSettings::IniFormat).value("fixture").toString(),
                 QString("Original application"));

        ProfileBackup::recover(path, settings_path);
        QVERIFY(!QFile::exists(path + ".profile-restore.json"));
        const auto retry_recovery = ProfileBackup::restore(archive, path, settings_path, manifest.fingerprint);
        QVERIFY(retry_recovery != recovery.path());
        check_recovery_profile(path, "Replacement application");
        QVERIFY(!QTest::currentTestFailed());
        QCOMPARE(QSettings(settings_path, QSettings::IniFormat).value("fixture").toString(),
                 QString("Replacement application"));
    }
    void migrate_profile_storage_data() {
        QTest::addColumn<bool>("portable");
        QTest::addColumn<bool>("nested_settings");
        QTest::newRow("installed-flat") << false << false;
        QTest::newRow("installed-XLibrary") << false << true;
        QTest::newRow("portable") << true << false;
    }
    void migrate_profile_storage() {
        QFETCH(bool, portable);
        QFETCH(bool, nested_settings);
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto previous = temporary.filePath(portable ? "data" : "XLibrary");
        const auto current = portable ? previous : temporary.filePath("Fora.Deck");
        QVERIFY(QDir().mkpath(previous));
        const auto previous_database = previous + "/xlibrary.db";
        const auto database_path = current + "/foradeck.db";
        const auto previous_settings_dir = nested_settings ? previous + "/XLibrary" : previous;
        QVERIFY(QDir().mkpath(previous_settings_dir));
        const auto previous_settings = previous_settings_dir + "/settings.ini";
        {
            Database database(previous_database);
            database.save_application(record());
            QSettings settings(previous_settings, QSettings::IniFormat);
            settings.setValue("behavior/autostart", true);
            settings.setValue(profile_settings::token_marker, true);
            settings.sync();
            QCOMPARE(settings.status(), QSettings::NoError);
        }
        ProfileBackup::migrate_storage(database_path, portable);
        QVERIFY(QFileInfo::exists(previous_database));
        {
            Database migrated(database_path);
            QCOMPARE(migrated.read().applications.size(), 1);
            migrated.remove_application(migrated.read().applications.front().id);
        }
        QSettings settings(current + "/settings.ini", QSettings::IniFormat);
        QVERIFY(settings.value("behavior/autostart").toBool());
        QVERIFY(settings.value("profile/autostart_pending").toBool());
        QVERIFY(settings.value(profile_settings::token_marker).toBool());
        QCOMPARE(settings.value(profile_settings::previous_token_profile).toString(), previous_settings);
        ProfileBackup::migrate_storage(database_path, portable);
        QVERIFY(Database(database_path).read().applications.isEmpty());
    }
#ifdef Q_OS_LINUX
    void legacy_autostart_failure_keeps_the_current_entry() {
        QTemporaryDir config;
        QVERIFY(config.isValid());
        constexpr auto key = "XDG_CONFIG_HOME";
        const auto old = qgetenv(key);
        QVERIFY(qputenv(key, QFile::encodeName(config.path())));
        const auto restore = qScopeGuard([&] { old.isNull() ? qunsetenv(key) : qputenv(key, old); });
        const auto legacy = config.filePath("autostart/io.github.LapplandJulia.XLibrary.desktop");
        const auto current = config.filePath("autostart/io.github.ForaSource.ForaDeck.desktop");
        const auto contents = [&] {
            QFile file(current);
            return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
        };
        QString error;
        QVERIFY2(Application::set_autostart(false, error), qPrintable(error));
        const auto disabled = contents();
        QVERIFY(disabled.contains("Hidden=true"));
        QVERIFY(QDir().mkdir(legacy));
        QVERIFY(!Application::set_autostart(true, error));
        QVERIFY(!error.isEmpty());
        QCOMPARE(contents(), disabled);
        QVERIFY(QDir().rmdir(legacy));

        QFile previous(legacy);
        QVERIFY(previous.open(QIODevice::WriteOnly));
        QVERIFY(previous.write("[Desktop Entry]\nName=XLibrary\n") > 0);
        previous.close();
        QVERIFY2(Application::set_autostart(true, error), qPrintable(error));
        QVERIFY(!QFileInfo::exists(legacy));
        QVERIFY(contents().contains(" --background"));
        QVERIFY2(Application::set_autostart(false, error), qPrintable(error));
        QCOMPARE(contents(), disabled);
    }

    void retries_portable_migration_after_database_publication_fails() {
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto previous_database = temporary.filePath("xlibrary.db");
        const auto database_path = temporary.filePath("foradeck.db");
        const auto settings_path = temporary.filePath("settings.ini");
        seed_recovery_profile(previous_database, settings_path, "Portable application");
        QVERIFY(!QTest::currentTestFailed());
        {
            QSettings settings(settings_path, QSettings::IniFormat);
            settings.setValue("behavior/autostart", true);
            settings.setValue(profile_settings::token_marker, true);
            settings.sync();
            QCOMPARE(settings.status(), QSettings::NoError);
        }

        // A dangling link passes the existence check but blocks both rename and the copy fallback.
        QVERIFY(QFile::link(temporary.filePath("missing/foradeck.db"), database_path));
        QVERIFY(!QFileInfo::exists(database_path));
        QString error;
        try {
            ProfileBackup::migrate_storage(database_path, true);
        } catch (const std::runtime_error &failure) {
            error = QString::fromUtf8(failure.what());
        }
        QCOMPARE(error, QString("Cannot publish the migrated profile database"));
        QVERIFY(QFileInfo(database_path).isSymLink());
        QVERIFY(!QFileInfo::exists(database_path));
        check_recovery_profile(previous_database, "Portable application");
        QVERIFY(!QTest::currentTestFailed());

        const auto check_settings = [&] {
            const QSettings settings(settings_path, QSettings::IniFormat);
            QCOMPARE(settings.value("fixture").toString(), QString("Portable application"));
            QVERIFY(settings.value("behavior/autostart").toBool());
            QVERIFY(settings.value("profile/autostart_pending").toBool());
            QVERIFY(settings.value(profile_settings::token_marker).toBool());
            QCOMPARE(settings.value(profile_settings::previous_token_profile).toString(), settings_path);
        };
        check_settings();
        QVERIFY(!QTest::currentTestFailed());

        QVERIFY(QFile::remove(database_path));
        ProfileBackup::migrate_storage(database_path, true);
        QVERIFY(QFileInfo(database_path).isFile());
        check_recovery_profile(database_path, "Portable application");
        QVERIFY(!QTest::currentTestFailed());
        check_settings();
    }
#endif
    void changed_backup_uses_the_active_language() {
        struct TestTranslator final : QTranslator {
            bool isEmpty() const override { return false; }
            QString translate(const char *context, const char *source, const char *, int) const override {
                if (qstrcmp(context, "Fora.Deck") == 0 &&
                    qstrcmp(source, "The profile backup changed after preview; inspect it again") == 0)
                    return QStringLiteral("Translated backup message");
                return {};
            }
        } translator;
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto database_path = temporary.filePath("profile.db");
        const auto settings_path = temporary.filePath("settings.ini");
        const auto first = temporary.filePath("first.foradeckprofile");
        const auto replacement = temporary.filePath("replacement.foradeckprofile");
        {
            Database db(database_path);
            db.save_application(record());
        }
        ProfileBackup::create(first, database_path, settings_path);
        const auto preview = ProfileBackup::inspect(first);
        {
            QSettings settings(settings_path, QSettings::IniFormat);
            settings.setValue("test/setting", "keep the local profile");
            settings.sync();
        }
        ProfileBackup::create(replacement, database_path, settings_path);
        QVERIFY(preview.fingerprint != ProfileBackup::inspect(replacement).fingerprint);

        QVERIFY(QCoreApplication::installTranslator(&translator));
        const auto uninstall = qScopeGuard([&] { QCoreApplication::removeTranslator(&translator); });
        try {
            ProfileBackup::restore(replacement, database_path, settings_path, preview.fingerprint);
            QFAIL("A different backup must be previewed before restoring it");
        } catch (const std::runtime_error &error) {
            QCOMPARE(QString::fromUtf8(error.what()), QStringLiteral("Translated backup message"));
        }
        QCOMPARE(Database(database_path).read().applications.size(), 1);
        QCOMPARE(QSettings(settings_path, QSettings::IniFormat).value("test/setting").toString(),
                 QStringLiteral("keep the local profile"));
    }

    void backup_roundtrip_data() {
        QTest::addColumn<bool>("previous");
        QTest::newRow("current format") << false;
        QTest::newRow("previous format") << true;
    }
    void backup_roundtrip() {
        QFETCH(bool, previous);
        QTemporaryDir temporary;
        QVERIFY(temporary.isValid());
        const auto database_path = temporary.filePath("profile.db");
        const auto settings_path = temporary.filePath("settings.ini");
        const auto backup_path = temporary.filePath(previous ? "backup.xlprofile" : "backup.foradeckprofile");
        qint64 id = 0;
        {
            Database db(database_path);
            id = db.save_application(record());
            scenario_record scenario;
            scenario.name = "Test scenario";
            scenario.steps = {{id, 250, true, {}}};
            db.save_scenario(scenario);
            db.record_launch(id);
            db.save_target_shortcut(false, id, "Ctrl+Alt+T");
        }
        {
            QSettings settings(settings_path, QSettings::IniFormat);
            settings.setValue("test/setting", "saved value");
            settings.setValue(profile_settings::token_marker, true);
            settings.setValue(profile_settings::previous_token_profile, "local credential address");
            settings.sync();
        }
        ProfileBackup::create(backup_path, database_path, settings_path);
        if (previous) {
            Database backup(backup_path);
            foradeck::sqlite_execute(backup.get_connection(), R"(
                UPDATE _foradeck_profile_manifest SET format_id='io.github.LapplandJulia.XLibrary.profile';
                ALTER TABLE _foradeck_profile_manifest RENAME TO _xlibrary_profile_manifest;
                ALTER TABLE _foradeck_profile_counts RENAME TO _xlibrary_profile_counts;
                ALTER TABLE _foradeck_profile_settings RENAME TO _xlibrary_profile_settings;
            )");
        }
        const auto manifest = ProfileBackup::inspect(backup_path);
        QVERIFY(!manifest.fingerprint.isEmpty());
        auto wrong_fingerprint = manifest.fingerprint;
        wrong_fingerprint[0] = static_cast<char>(wrong_fingerprint[0] ^ 1);
        QVERIFY_THROWS_EXCEPTION(std::exception,
                                 ProfileBackup::restore(backup_path, database_path, settings_path, wrong_fingerprint));
        {
            Database db(database_path);
            db.remove_application(id);
        }
        {
            QSettings changed_settings(settings_path, QSettings::IniFormat);
            changed_settings.setValue("test/setting", "changed after backup");
            changed_settings.sync();
        }
        // SQLite recovery accepts arbitrary extensions. A complete profile must go through its own restore flow.
        const auto disguised = temporary.filePath("complete.sqlite");
        QVERIFY(QFile::copy(backup_path, disguised));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, Database::restore_backup(disguised, database_path));
        QVERIFY(Database(database_path).read().applications.isEmpty());
        QCOMPARE(QSettings(settings_path, QSettings::IniFormat).value("test/setting").toString(),
                 QString("changed after backup"));
        const auto retry = temporary.filePath("retry.foradeckprofile");
        ProfileBackup::create(retry, database_path, settings_path);
        QCOMPARE(ProfileBackup::inspect(retry).counts.value("applications", -1), 0);
        ProfileBackup::restore(backup_path, database_path, settings_path, manifest.fingerprint);
        {
            Database restored(database_path);
            const auto snapshot = restored.read();
            QCOMPARE(snapshot.applications.size(), 1);
            QCOMPARE(snapshot.applications.front().aliases, record().aliases);
            QCOMPARE(snapshot.applications.front().tags, record().tags);
            QVERIFY(snapshot.applications.front().favorite);
            QCOMPARE(snapshot.applications.front().default_launch_profile, QString("profile:Default"));
            QVERIFY(snapshot.applications.front().last_launch > 0);
            QCOMPARE(snapshot.scenarios.size(), 1);
            QCOMPARE(snapshot.scenarios.front().steps.front().application_id, id);
            QCOMPARE(snapshot.target_shortcuts.size(), 1);
            foradeck::validate_profile(restored.get_connection());
        }
        QSettings restored_settings(settings_path, QSettings::IniFormat);
        QCOMPARE(restored_settings.value("test/setting").toString(), QString("saved value"));
        QCOMPARE(restored_settings.value(profile_settings::previous_token_profile).toString(),
                 QString("local credential address"));
        ProfileBackup::recover(database_path, settings_path);
        QFile damaged(temporary.filePath("bad.foradeckprofile"));
        QVERIFY(damaged.open(QIODevice::WriteOnly));
        damaged.write("broken archive");
        damaged.close();
        QVERIFY_THROWS_EXCEPTION(std::exception, ProfileBackup::inspect(damaged.fileName()));
        QVERIFY_THROWS_EXCEPTION(std::exception, ProfileBackup::restore(damaged.fileName(), database_path,
                                                                        settings_path, manifest.fingerprint));
        QCOMPARE(Database(database_path).read().applications.size(), 1);
    }
};
QTEST_GUILESS_MAIN(CoreTest)
#include "core_test.moc"
