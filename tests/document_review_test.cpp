#include <QTemporaryDir>
#include <QTest>
#include <QUrl>

#include "DocumentReview.h"
using namespace document_review;

namespace {
file_match document(const QString &name, const QString &body = {}) {
    file_match file;
    file.name = name;
    file.path = "/checked/" + name;
    file.context = body;
    file.excerpt = body;
    return file;
}
}

class DocumentReviewTest final : public QObject {
    Q_OBJECT
private slots:
    void representative_requests() {
        const auto lines = split_list("1. Пришлите счёт №452 ООО «Север»\n"
                                      "2) Договор №К-802/24\n"
                                      "• Акт №19; Отчёт №501\n"
                                      "Please send approved terms.pdf\n"
                                      "  invoice #777 customer North\n"
                                      "- Договор №8\n"
                                      "Счет 609\n"
                                      "Нужны последние версии договора 700\n"
                                      "Акт выполненных работ №14\n");
        QCOMPARE(lines.size(), 10);
        const QVector<file_match> texts{document("scan1.pdf", "Счёт № 452\nООО «Север»\nОплата до 10 числа."),
                                        document("scan2.pdf", "Счет №452\nЗаказчик: ООО «Юг»"),
                                        document("source.docx", "Договор №К-802/24\nЗаказчик: Альфа"),
                                        document("random.txt", "Акт № 19 от 06.03.2025"),
                                        document("correction.txt", "Акт №19, исправленное издание"),
                                        document("similar.md", "Отчёт №5012"),
                                        document("north.pdf", "Invoice #777\nCustomer North"),
                                        document("other.pdf", "Contract #777\nCustomer North"),
                                        document("receipt.pdf", "Счет №55 к договору №8"),
                                        document("party-1.pdf", "Счет 609, ООО «Север»"),
                                        document("party-2.pdf", "Счет 609, ООО «Юг»"),
                                        document("draft.pdf", "Договор 700, проект"),
                                        document("certificate.txt", "Акт выполненных работ №14")};
        const QVector<file_match> names{document("approved terms.pdf"), document("approved terms copy.pdf")};
        const auto check = [&](int position) { return evaluate(parse(lines[position]), names, texts); };
        const auto first = check(0);
        QCOMPARE(first.state(), status::found);
        QCOMPARE(first.choices.first().file.name, "scan1.pdf");
        QVERIFY(!first.choices.first().name_match);
        QVERIFY(first.choices.first().file.excerpt.contains("452"));
        QCOMPARE(check(1).state(), status::found);
        QCOMPARE(check(2).state(), status::options);
        QCOMPARE(check(2).choices.size(), 2);
        QCOMPARE(check(3).state(), status::missing);
        QCOMPARE(check(4).state(), status::found);
        QVERIFY(check(4).choices.first().name_match);
        QCOMPARE(check(5).state(), status::found);
        QCOMPARE(check(6).state(), status::missing);
        QCOMPARE(check(7).state(), status::options);
        QCOMPARE(check(8).state(), status::options);
        QCOMPARE(check(9).state(), status::found);
    }

    void type_without_number_only_offers_candidates() {
        const QVector<file_match> texts{document("one.txt", "Акт выполненных работ №17\nООО «Море»"),
                                        document("two.txt", "Договор №19\nООО «Восток»"),
                                        document("three.txt", "Договор №20\nООО «Запад»"),
                                        document("four.txt", "Invoice #23\nCustomer North"),
                                        document("five.txt", "Invoice #24\nCustomer South"),
                                        document("six.txt", "Актёрский состав"),
                                        document("seven.txt", "Счёт №120 по договору №19\nООО «Восток»")};
        const auto candidate = [&](const QString &line, const QString &name) {
            const auto item = parse(line);
            QVERIFY2(!item.key.isEmpty() && item.uncertain, qPrintable(line));
            const auto answer = evaluate(item, {}, texts);
            QCOMPARE(answer.state(), status::options);
            QCOMPARE(answer.choices.size(), 1);
            QCOMPARE(answer.choices.front().file.name, name);
            QVERIFY(!answer.choices.front().exact);
        };
        candidate("Акт", "one.txt");
        candidate("Акт выполненных работ", "one.txt");
        candidate("Договор ООО «Восток»", "two.txt");
        candidate("Invoice Customer North", "four.txt");
        const auto requests = split_list("Нужен акт\nPlease send the invoice Customer North");
        QCOMPARE(requests.size(), 2);
        candidate(requests.front(), "one.txt");
        candidate(requests.back(), "four.txt");
        QCOMPARE(evaluate(parse("Договор"), {}, texts).choices.size(), 2);
        QCOMPARE(evaluate(parse("Договор ООО «Юг»"), {}, texts).state(), status::missing);
        QCOMPARE(evaluate(parse("Certificate"), {document("Certificate.pdf")}, {}).state(), status::options);
    }

    void require_a_document_title_and_consistent_evidence() {
        const auto invoice = parse("Счёт №452");
        for (const auto &message : {"Пришлите счёт №452 до пятницы.", "Счёт №452 пришлите до пятницы.",
                                    "Приложение к счёту №452", "Please send invoice #452", "Письмо по теме\nСчёт №452"})
            QCOMPARE(evaluate(invoice, {}, {document("mail.txt", message)}).state(), status::options);
        for (const auto &text : {"Счёт 10.02.2025", "Счёт 10/02/2025", "Счёт 10-02-2025"})
            QVERIFY(evaluate(parse("Счёт №10"), {}, {document("date.txt", text)}).state() != status::found);
        const auto named = document("Счёт №452 ООО «Север».txt");
        const auto requested = parse("Счёт №452 ООО «Север»");
        QCOMPARE(evaluate(requested, {named}, {document(named.name, "Счёт №452 ООО «Юг»")}).state(), status::options);
        QCOMPARE(evaluate(invoice, {named}, {document(named.name, "Акт №452")}).state(), status::options);
        QCOMPARE(evaluate(invoice, {named}, {document(named.name, "Счёт №789\nОснование №452")}).state(),
                 status::options);
        QCOMPARE(evaluate(requested, {named}, {document(named.name, "Счёт №452 ООО «Север»")}).state(), status::found);
        QCOMPARE(parse("Счёт-452").key, "452");
        QCOMPARE(evaluate(parse("Счёт-452"), {}, {document("x.txt", "Счёт №452")}).state(), status::found);
    }

    void full_reference_and_announcements() {
        const auto invoice = parse("Счёт №455");
        for (const auto &number : {"455.1", "455‑А", "455 / 24", "455/24", "455-А/4"}) {
            const auto body = QStringLiteral("Счёт №") + number;
            QVERIFY2(!has_reference(body, "455"), number);
            QCOMPARE(evaluate(invoice, {}, {document("one.txt", body)}).state(), status::missing);
        }
        QCOMPARE(evaluate(parse("Счёт №455.1"), {}, {document("one.txt", "Счёт №455.1")}).state(), status::found);
        QCOMPARE(evaluate(parse("Акт №455/24"), {}, {document("one.txt", "Акт №455 / 24")}).state(), status::found);
        QCOMPARE(evaluate(parse("Акт №455 / 24"), {}, {document("one.txt", "Акт №455 / 24")}).state(), status::found);
        QCOMPARE(evaluate(invoice, {}, {document("one.txt", "Счёт №455 - А")}).state(), status::options);
        QCOMPARE(evaluate(parse("Договор №455-А"), {}, {document("one.txt", "Договор №455‑А")}).state(), status::found);
        QCOMPARE(evaluate(invoice, {}, {document("Счёт №889.txt", "Счёт №455")}).state(), status::options);
        for (const auto &note : {"Счёт №455 просим прислать до пятницы.", "Счёт №455\nДоговор №9412\nАкт №17",
                                 "Счёт №455, договор и акт нужны к пятнице.", "Счёт №455 аннулирован.",
                                 "Счёт №455. Черновик, не отправлять.", "Invoice #455, contract and certificate",
                                 "Invoice #455 cancelled. Replacement invoice #123."}) {
            QCOMPARE(evaluate(invoice, {}, {document("message.txt", note)}).state(), status::options);
            QCOMPARE(describe("message.txt", note).type, kind::other);
        }
    }

    void indexed_reference_variants_are_checked_before_confirmation() {
        QTemporaryDir directory(QDir::current().filePath("checklist-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        const auto private_folder = root + "/private";
        const auto names_only = directory.filePath("names");
        QVERIFY(QDir().mkpath(private_folder));
        QVERIFY(QDir().mkpath(names_only));
        const auto write = [](const QString &path, const QString &contents) {
            QFile file(path);
            const auto body = contents.toUtf8();
            return file.open(QIODevice::WriteOnly) && file.write(body) == body.size();
        };
        QVERIFY(write(root + "/one.txt", "Договор №501/26\nООО «Море»"));
        QVERIFY(write(root + "/two.txt", "Договор №501 / 26\nООО «Море»\nРедакция 2"));
        QVERIFY(write(root + "/three.txt", "Счёт №502-26"));
        QVERIFY(write(root + "/four.txt", "Счёт №502‑26\nИсправленная версия"));
        QVERIFY(write(root + "/five.txt", "Акт №К–503 / 24"));
        QVERIFY(write(root + "/six.txt", "Счёт №504\n" + QString(640, 'x') + "\nАннулирован"));
        QVERIFY(write(root + "/seven.txt",
                      "Счёт №505\nПокупатель ООО «Север»\n" + QString(640, 'x') + "\nПокупатель ООО «Юг»"));
        QVERIFY(write(root + "/eight.txt", "Счёт №506.1"));
        QVERIFY(write(root + "/nine.txt", "Счёт №507 по договору №501 / 26\nООО «Море»"));
        QVERIFY(write(root + "/ten.txt", "Счёт №1508 по договору №508"));
        QVERIFY(write(private_folder + "/private.txt", "Акт №К-503/24"));
        QVERIFY(write(names_only + "/unapproved.txt", "Акт №К-503/24"));
        QVERIFY(write(names_only + "/Договор №509‑А.txt", "Private terms"));
        QVERIFY(write(names_only + "/Счёт №511.txt", "Private terms"));
        QVERIFY(write(names_only + "/Расчёт №512.txt", "Private terms"));
        FileManager files(directory.filePath("profile"));
        content_settings selected{true, {root}};
        selected.features.photos = selected.features.video = false;
        files.configure(file_search_mode::selected, {root, names_only}, {private_folder}, selected);
        QTRY_VERIFY_WITH_TIMEOUT(
            !files.indexing_names() && !files.indexing_contents() && files.analysis_progress().ready == 10, 15000);
        QVERIFY(!partial_index(files));
        QObject receiver;
        const auto revision = std::make_shared<std::atomic<quint64>>(1);
        const auto lookup = [&](const QString &key, int limit = max_hits, bool checklist = true) {
            std::optional<indexed_matches> matches;
            QObject target;
            search_reference(files, key, &target, revision, checklist, limit,
                             [&](indexed_matches result) { matches = std::move(result); });
            if (!QTest::qWaitFor([&] { return matches.has_value(); }, 5000))
                QTest::qFail("Reference search timed out", __FILE__, __LINE__);
            return matches.value_or(indexed_matches{});
        };
        const auto check = [&](const QString &request) {
            const auto item = parse(request);
            const auto candidates = lookup(item.key);
            return evaluate(item, {}, candidates.files, candidates.limited, candidates.beginnings);
        };
        for (const auto &request : {"Договор №501/26", "Договор №501 / 26", "Счёт №502-26", "Счёт №502‑26"}) {
            const auto answer = check(request);
            QCOMPARE(answer.state(), status::options);
            QCOMPARE(answer.choices.size(), 2);
            QVERIFY(!answer.limited);
        }
        const auto unnumbered = check("Счет");
        QCOMPARE(unnumbered.state(), status::options);
        QCOMPARE(unnumbered.choices.size(), check("Счёт").choices.size());
        QVERIFY(unnumbered.choices.first().file.excerpt.contains("Счёт"));
        const auto unique = check("Акт №К-503/24");
        QCOMPARE(unique.state(), status::found);
        const auto &hit = unique.choices.front().file;
        QCOMPARE(hit.name, "five.txt");
        QCOMPARE(hit.phrase, "\"К–503 / 24\"");
        QCOMPARE(hit.highlights.size(), 1);
        const auto [start, length] = hit.highlights.first();
        QCOMPARE(hit.context.mid(start, length), "К–503 / 24");
        QVERIFY(hit.excerpt.contains("К–503 / 24"));
        QCOMPARE(check("Счёт №504").state(), status::options);
        QCOMPARE(check("Счёт №505 Покупатель ООО «Север»").state(), status::options);
        QCOMPARE(check("Счёт №506").state(), status::missing);
        const auto embedded = lookup("508");
        QCOMPARE(embedded.files.size(), 1);
        const auto &reference = embedded.files.front();
        QCOMPARE(reference.highlights.size(), 1);
        QCOMPARE(reference.highlights.front().first, reference.context.lastIndexOf("508"));
        std::optional<QVector<file_match>> names;
        files.search(
            name_query("509-А"), revision->load(), &receiver,
            [&](quint64, QVector<file_match> hits) { names = std::move(hits); }, revision);
        QTRY_VERIFY(names.has_value());
        QCOMPARE(evaluate(parse("Договор №509-А"), *names, {}).state(), status::options);
        QVERIFY(lookup("509-А").files.isEmpty());
        names.reset();
        files.search(
            name_query("Счет"), revision->load(), &receiver,
            [&](quint64, QVector<file_match> hits) { names = std::move(hits); }, revision);
        QTRY_VERIFY(names.has_value());
        const auto named = evaluate(parse("Счет"), *names, {});
        QCOMPARE(named.state(), status::options);
        QCOMPARE(named.choices.size(), 1);
        QCOMPARE(named.choices.front().file.name, "Счёт №511.txt");
        const auto clipped = lookup("502-26", 1);
        QVERIFY(clipped.limited);
        QCOMPARE(clipped.files.size(), 1);
        QCOMPARE(evaluate(parse("Счёт №502-26"), {}, clipped.files, clipped.limited).state(), status::options);
        const auto related = lookup("501/26", max_hits, false);
        QCOMPARE(related.files.size(), 3);
        QVERIFY(related.beginnings.isEmpty());
        const auto literal = content_index::find(
            files.analysis_scope(), {}, 0, max_hits, [](file_match &) { return true; }, [] { return false; },
            "\"501/26\"");
        QCOMPARE(literal.size(), 1);
        QCOMPARE(literal.first().name, "one.txt");
        files.pause_content(true);
        QVERIFY(partial_index(files));
        QVERIFY(!partial_index(files, false));
        bool obsolete = false;
        search_reference(files, "501/26", &receiver, revision, true, max_hits,
                         [&](indexed_matches) { obsolete = true; });
        files.configure(file_search_mode::off);
        QVERIFY(lookup("501/26").files.isEmpty());
        QTRY_VERIFY(receiver.children().isEmpty());
        QVERIFY(!obsolete);
    }

    void conflicting_edition_is_never_a_single_confirmed_match() {
        const auto item = parse("Счёт №455");
        for (const auto &text :
             {"Счёт №455, №456", "Счёт №455\nИсправленный счёт №458", "Счёт №455, черновик. Не утверждён",
              "Счёт №455\nНе действителен", "Счёт №455\nОбразец", "Счёт №455\nРедакция 1\nРедакция 2",
              "Draft invoice #455, not approved for payment", "Invoice #455, superseded by invoice #491",
              "Счёт №455\nНе оплачивать.", "Счёт №455\nОшибочно выставлен.", "Счёт №455\nВыставлен ошибочно.",
              "Invoice #455\nDo not pay.", "Invoice #455\nIssued in error."})
            QCOMPARE(evaluate(item, {}, {document("scan.txt", text)}).state(), status::options);
        const auto combined = document("scan.txt", "Счёт №455\n" + QString(800, 'x') + "\fСчёт №455\nРедакция 2");
        QCOMPARE(evaluate(item, {}, {combined}).state(), status::options);
        auto offline = document("old.txt", "Счёт №455");
        offline.available = false;
        const auto answer = evaluate(item, {}, {offline, document("current.txt", "Счёт №455")});
        QVERIFY(answer.limited);
        QCOMPARE(answer.state(), status::options);
    }

    void order_checklists_require_a_separate_order_reference() {
        const auto rows = split_list("по заказу 452 нужны договор, счёт и акт");
        QCOMPARE(rows, QStringList({"Договор по заказу №452", "Счёт по заказу №452", "Акт по заказу №452"}));
        const auto english = split_list("Order 452: contract, invoice and certificate");
        QCOMPARE(english,
                 QStringList({"Contract for order #452", "Invoice for order #452", "Certificate for order #452"}));
        QCOMPARE(split_list("For order 452, send the contract, invoice and certificate."), english);
        QCOMPARE(split_list("по заказу 452 нужны договор, счёт и архив").size(), 1);
        const QVector<file_match> texts{document("contract.txt", "Договор №19 по заказу №452\nООО «Море»"),
                                        document("invoice1.txt", "Счёт №120 по заказу №452"),
                                        document("invoice2.txt", "Invoice #120 for order #452\nRevision 2"),
                                        document("wrong-kind.txt", "Акт №452"),
                                        document("wrong-key.txt", "Акт №45 по заказу №452.1")};
        for (const auto &list : {rows, english}) {
            const auto first = parse(list.at(0));
            QCOMPARE(first.key, "452");
            QCOMPARE(first.type, kind::contract);
            QVERIFY(first.by_order && !first.uncertain);
            QCOMPARE(evaluate(first, {}, texts).state(), status::found);
            QCOMPARE(evaluate(parse(list.at(1)), {}, texts).state(), status::options);
            QCOMPARE(evaluate(parse(list.at(2)), {}, texts).state(), status::missing);
        }
        QCOMPARE(evaluate(parse("Договор №452"), {}, texts).state(), status::options);
        QCOMPARE(evaluate(parse("Договор №19"), {}, texts).state(), status::found);
    }

    void verify_party_role_legal_form_and_full_name() {
        const auto party = parse("Счёт №452 ООО «Север»");
        QCOMPARE(evaluate(party, {}, {document("one.txt", "Счёт №452\nАО «Север»")}).state(), status::missing);
        QCOMPARE(evaluate(party, {}, {document("one.txt", "Счёт №452\nООО Север Строй")}).state(), status::missing);
        QCOMPARE(evaluate(party, {}, {document("one.txt", "Счёт №452\nПокупатель Север")}).state(), status::options);
        const auto mixed = document("two.txt", "Счёт №452\nПоставщик ООО «Север»\nПокупатель ООО «Юг»");
        QCOMPARE(evaluate(parse("Счёт №452 Покупатель ООО «Север»"), {}, {mixed}).state(), status::missing);
        QCOMPARE(evaluate(parse("Счёт №452 Покупатель ООО «Юг»"), {}, {mixed}).state(), status::found);
        const auto first = describe("a.txt", mixed.context);
        const auto other = describe("b.txt", "Счёт №452\nПоставщик ООО «Север»\nПокупатель ООО «Море»");
        const auto reordered = describe("b.txt", "Счёт №452\nПокупатель ООО «Юг»\nПоставщик ООО «Север»");
        QCOMPARE(relate(first, other), relationship::unrelated);
        QCOMPARE(relate(first, reordered), relationship::revision);
        QCOMPARE(relate(first, describe("Счёт №999.txt", mixed.context)), relationship::unrelated);
        const auto contradictory = document("three.txt", mixed.context + "\nПокупатель ООО «Море»");
        QCOMPARE(evaluate(parse("Счёт №452 Покупатель ООО «Юг»"), {}, {contradictory}).state(), status::options);
        QCOMPARE(relate(describe("a.txt", "Договор №452\nООО «Север»"), describe("b.txt", "Договор №452\nАО «Север»")),
                 relationship::unrelated);
    }

    void year_evidence_and_conflicts() {
        const auto period =
            reporting_period("updated 2026.docx", "Годовой отчёт за 2022 год\nВ сравнении с 2021 прибыль выросла.");
        QCOMPARE(period.year, 2022);
        QVERIFY(!period.from_name && !period.conflict && period.evidence.contains("2022"));
        QCOMPARE(reporting_period("comparison.txt", "Результаты за 2025 год в сравнении с 2022 годом").year, 0);
        QCOMPARE(reporting_period("result.txt", "Отчёт за 2025 год в сравнении с 2022 годом").year, 2025);
        QCOMPARE(reporting_period("result.txt", "2024 Annual Report\nCompared to 2023").year, 2024);
        QCOMPARE(reporting_period("result.txt", "Итоги\nОтчетный период: 2020").year, 2020);
        for (const auto &text : {"Отчёт №2022", "Report due 2022", "Report dated 2022-10-10", "Report 2022-10-10",
                                 "Отчёт от 2022 года", "Отчёт содержит 2022 строки"})
            QCOMPARE(reporting_period("notes.txt", text).year, 0);
        QCOMPARE(reporting_period("notes.txt", "Отчёт за октябрь 2022 г.").year, 2022);
        QCOMPARE(reporting_period("notes.txt", "Report for Q4 2022").year, 2022);
        for (const auto &note : {"По данным «Отчёт за 2022 год»", "Приложение «Отчёт за 2022 год»",
                                 "Базовый отчёт за 2022 год для сравнения", "Source: “Report for 2022”"}) {
            QCOMPARE(reporting_period("notes.txt", note).year, 0);
            const auto checked = reporting_period("notes.txt", QString("Отчёт о работе за 2025 год\n") + note);
            QCOMPARE(checked.year, 2025);
            QVERIFY(!checked.conflict);
        }
        for (const auto &range : {"Отчёт за 2022–23 годы", "Отчёт за 2022 / 23 годы", "Report for 2022-23"}) {
            const auto checked = reporting_period("notes.txt", range);
            QCOMPARE(checked.year, 0);
            QVERIFY(checked.conflict);
        }
        QVERIFY(describe("report draft.txt", "Report for 2022\nAPPROVED\nDetails").sensitive);
        QVERIFY(describe("отчёт черновик.txt", "Отчёт за 2022\nУтверждено\nВыручка").sensitive);
        const auto named = reporting_period("отчет_2021_финальный.pdf", {});
        QCOMPARE(named.year, 2021);
        QVERIFY(named.from_name);
        const auto conflict = reporting_period("отчёт_2021.pdf", "Отчёт за 2023 год");
        QVERIFY(conflict.conflict && !conflict.year);
        QVERIFY(conflict.evidence.contains("2021") && conflict.evidence.contains("2023"));
        const auto multiple = reporting_period("overview.pdf", "Отчёт за 2021–2023 годы");
        QVERIFY(multiple.conflict && !multiple.year);
        const auto draft = describe("report_2020_draft.docx", "Annual report for 2020\nClient Blue");
        const auto approved = describe("report_2020_final.pdf", "Annual report for 2020\nClient Blue");
        QCOMPARE(draft.version, edition::draft);
        QCOMPARE(approved.version, edition::final);
        QCOMPARE(draft.group_name, approved.group_name);
        QVERIFY(!draft.sensitive && approved.sensitive);
        QVERIFY(describe("отчёт_черновик.txt", "Финансовый отчёт за 2023").sensitive);
        auto file = document("report.txt");
        const auto key = correction_key(file);
        file.revision = 100;
        QVERIFY(correction_key(file) != key);
    }

    void report_body_is_not_a_request_for_the_report() {
        for (const auto &text :
             {"Отчёт за 2022 год\nЗадолженность отсутствует.",
              "Годовой отчёт за 2022 год\nДля завершения проекта нужно обновить освещение.",
              "Report for 2022\nTwo items are missing.", "Annual report for 2022\nRepairs are needed."}) {
            const auto report = describe("one.txt", text);
            QCOMPARE(report.type, kind::report);
            QCOMPARE(report.reporting.year, 2022);
        }
        for (const auto &text : {"Нужен отчёт за 2022 год", "Отчёт за 2022 год\nПришлите копию до пятницы",
                                 "Отчёт за 2022 год\nДоговор №43\nАкт №95", "Report for 2022 needed",
                                 "Report for 2022\nPlease send a signed copy.", "Report for 2022\nInvoice #59"})
            QCOMPARE(describe("letter.txt", text).type, kind::other);
    }

    void evidence_in_long_lines_contains_the_matched_text() {
        const auto filler = QStringLiteral("Операции по работам ").repeated(14);
        const auto report = reporting_period("one.txt", filler + "Отчёт за 2020 год");
        QCOMPARE(report.year, 2020);
        QVERIFY2(report.evidence.contains("Отчёт за 2020"), qPrintable(report.evidence));
        const auto contract = describe("two.txt", "Договор №АБ-19\nООО «Восток»");
        const auto invoice = describe("three.txt", "Счёт №452 " + filler + "по договору №АБ-19\nООО «Восток»");
        QString evidence;
        QCOMPARE(relate(contract, invoice, nullptr, &evidence), relationship::related);
        QVERIFY2(evidence.contains("договору №АБ-19"), qPrintable(evidence));
    }

    void protect_sensitive_or_ambiguous_reports() {
        reviewed_document item;
        item.in_downloads = item.indexed = true;
        item.copy.state = copy_status::exact;
        item.copy.drives = archive::placement::different_drives;
        const QString name = "отчёт_черновик.txt";
        const QString heading = "Годовой отчёт за 2022 год\n";
        item.info = describe(name, heading + "Проект озеленения");
        QVERIFY(item.review_extra_copy(2026));
        item.copy.partial = true;
        QVERIFY(!item.review_extra_copy(2026));
        item.copy.partial = false;
        for (const auto &gap : {QString(550, 'x'), QStringLiteral("line\n").repeated(125)}) {
            item.info = describe("report_2022_draft.txt", "Report for 2022 " + gap + " Report for 2024");
            QVERIFY(item.info.reporting.conflict);
            QCOMPARE(item.info.reporting.year, 0);
            QVERIFY(!item.review_extra_copy(2026));
        }
        for (const auto &title : {"Отчёт за 2022 год. Проект «Маяк»", "Проект «Маяк». Отчёт за 2022 год",
                                  "Report for 2022. Project Sunrise"}) {
            item.info = describe("one.txt", title);
            QCOMPARE(item.info.reporting.year, 2022);
            QVERIFY(item.info.version != edition::draft);
            QVERIFY(!item.review_extra_copy(2026));
        }
        item.info = describe(name, heading + "Проект озеленения");
        item.file.saved = true;
        QVERIFY(!item.review_extra_copy(2026));
        item.file.saved = false;
        for (const auto &contents :
             {"Прибыль и убытки. Выручка 300000 руб.", "Заработная плата", "Штатное расписание",
              "Табель учёта рабочего времени", "Персональные данные", "УТВЕРЖДАЮ\nДиректор", "Revenue and expenses",
              "Personnel", "Salary", "Сумма к оплате 5000 рублей", "НДС 20 процентов", "Начисления на ФОТ",
              "Срок хранения 10 лет", "Итоговая сумма: 4000 рублей", "Премии по отделам", "Аудиторское заключение"}) {
            item.info = describe(name, heading + contents);
            QVERIFY2(item.info.sensitive, contents);
            QVERIFY(!item.review_extra_copy(2026));
        }
        for (const auto &status : {"Не подписан", "Не утверждён", "Not signed", "Not approved",
                                   "Согласование не завершено", "Подписание запланировано на завтра"}) {
            item.info = describe(name, heading + status);
            QCOMPARE(item.info.version, edition::unknown);
            QVERIFY(!item.review_extra_copy(2026));
        }
        QVERIFY(describe(name, heading + "Подписант: Иванов").version != edition::signed_document);
        QVERIFY(describe(name, heading + "Итоговая сумма: 10 руб.").version != edition::final);
        QCOMPARE(describe(name, heading + "Подписано").version, edition::signed_document);
        QCOMPARE(describe(name, heading + "Утверждено").version, edition::final);
        for (const auto &file : {"отчёт_2022_03_14_черновик.txt", "отчёт_2022-3-7_черновик.txt"}) {
            item.info = describe(file, "Пояснения к показателям");
            QCOMPARE(item.info.reporting.year, 0);
            QVERIFY(!item.review_extra_copy(2026));
        }
        for (const auto &body : {"Направьте отчёт за 2022 год", "Акт №55 от 9 марта 2023\nОснование. Отчёт за 2022 год",
                                 "Please send the report for 2022"}) {
            item.info = describe("letter_draft.txt", body);
            QCOMPARE(item.info.reporting.year, 0);
            QVERIFY(item.info.type != kind::report);
            QVERIFY(!item.review_extra_copy(2026));
        }
        item.info = describe(name, heading + QString(12500, 'a') + "\nПОДПИСАН");
        QVERIFY(!item.review_extra_copy(2026));
        item.info = describe(name, "Отчёт за 2021–2023 годы");
        QVERIFY(item.info.reporting.conflict);
        item.info.reporting.year = 2023;
        item.info.reporting.corrected = true;
        QVERIFY(!item.review_extra_copy(2026));
    }

    void linked_documents_need_more_than_a_date() {
        const auto agreement = describe("first.txt", "Договор №К-42/23\nКонтрагент: ООО «Север»\n01.03.2025");
        const auto bill = describe("second.txt", "Счёт №881 по договору №К-42/23\nООО «Север»\n01.03.2025");
        const auto completed = describe("third.txt", "Акт выполненных работ №8 к договору №К-42/23\nООО «Север»");
        QCOMPARE(agreement.type, kind::contract);
        QCOMPARE(agreement.party, "север");
        QCOMPARE(bill.type, kind::invoice);
        QCOMPARE(completed.type, kind::acceptance);
        QString common;
        QCOMPARE(relate(agreement, bill, &common), relationship::related);
        QCOMPARE(common, "к-42/23");
        QCOMPARE(relate(bill, completed), relationship::related);
        const auto unknown = describe("new.txt", "Договор №К-42/23");
        QCOMPARE(relate(agreement, unknown), relationship::possible);
        QCOMPARE(relate(agreement, describe("copy.txt", "Договор №К-42/23\nООО «Север»")), relationship::revision);
        const auto different_party = describe("conflict.txt", "Счёт №881 по договору №К-42/23\nООО «Юг»");
        QCOMPARE(relate(agreement, different_party), relationship::unrelated);
        const auto later_bill = describe("bill.txt", "Счёт №882 по договору №К-42/23\nООО «Север»");
        QCOMPARE(relate(bill, later_bill, &common), relationship::related);
        QCOMPARE(common, "к-42/23");
        const auto coincidental = describe("other.txt", "Акт №881\nООО «Север»");
        QCOMPARE(relate(bill, coincidental), relationship::unrelated);
        const auto date_only = describe("nearby.txt", "Счет 01.03.2025\nООО «Север»");
        QVERIFY(date_only.references.isEmpty());
        QCOMPARE(relate(agreement, date_only), relationship::unrelated);
        const auto january = describe("a.txt", "Счёт №33 от 01.01.2024\nООО «Море»");
        const auto next_year = describe("b.txt", "Счёт №33 от 01.01.2025\nООО «Море»");
        QCOMPARE(relate(january, next_year), relationship::possible);
        QCOMPARE(relate(bill, describe("copy.txt", "Счёт №881 по договору №20\nООО «Север»")), relationship::possible);
        QCOMPARE(relate(describe("a.txt", "Договор №92\nООО «Север» ИНН 0123456789"),
                        describe("b.txt", "Договор №92\nООО «Север» ИНН 9876543210")),
                 relationship::unrelated);
    }

    void only_independent_copies_of_unprotected_drafts() {
        QTemporaryDir directory(QDir::current().filePath("reports-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto source = directory.filePath("report_2020_draft.txt");
        const auto target = directory.filePath("archive");
        QVERIFY(QDir().mkdir(target));
        QFile original(source);
        QVERIFY(original.open(QIODevice::WriteOnly));
        QCOMPARE(original.write("report 2020"), 11);
        original.close();
        file_match match;
        match.path = source;
        match.name = QFileInfo(source).fileName();
        match.modified = QFileInfo(source).lastModified().toMSecsSinceEpoch();
        match.size = QFileInfo(source).size();
        match.revision = FileManager::file_revision(source);
        workspace_item link;
        link.kind = workspace_item_kind::file;
        link.target = source;
        const auto reviewed =
            inspect({match}, {}, {{1, "Monthly close", {link}}}, {directory.path()}, directory.path());
        QCOMPARE(reviewed.size(), 1);
        auto item = reviewed.front();
        QCOMPARE(item.info.type, kind::report);
        QCOMPARE(item.info.reporting.year, 2020);
        QVERIFY(item.protected_location && item.in_downloads);
        QCOMPARE(item.workspaces, QStringList{"Monthly close"});
        link.kind = workspace_item_kind::url;
        link.target = QUrl::fromLocalFile(source).toString();
        const auto via_url = inspect({match}, {}, {{1, "Local link", {link}}}, {}, directory.path());
        QCOMPARE(via_url.size(), 1);
        QCOMPARE(via_url.front().workspaces, QStringList{"Local link"});
        const auto archive = archive::inspect_folder(target);
        auto states = check_copies(reviewed, archive);
        QCOMPARE(states.first().state, copy_status::not_found);
        QVERIFY(QFile::copy(source, target + "/renamed.txt"));
        states = check_copies(reviewed, archive);
        item.copy = states.first();
        QCOMPARE(item.copy.state, copy_status::exact);
        QVERIFY(!item.copy.partial);
        QVERIFY(current_copy(item, archive));
        const auto unrelated = directory.filePath("different archive");
        QVERIFY(QDir().mkdir(unrelated));
        QVERIFY(!current_copy(item, archive::inspect_folder(unrelated)));
        QVERIFY(!item.review_extra_copy(2026));
        item.copy.drives = archive::placement::different_drives;
        item.indexed = true;
        item.protected_location = false;
        QVERIFY(!item.review_extra_copy(2026));
        item.workspaces.clear();
        QVERIFY(item.review_extra_copy(2026));
        QVERIFY(QDir().mkdir(target + "/.foradeck-part-pending"));
        auto partial = item;
        partial.copy = check_copies(reviewed, archive).first();
        QCOMPARE(partial.copy.state, copy_status::exact);
        QVERIFY(partial.copy.partial);
        partial.copy.drives = archive::placement::different_drives;
        QVERIFY(!partial.review_extra_copy(2026));
        item.file.favorite = true;
        QVERIFY(!item.review_extra_copy(2026));
        item.file.favorite = false;
        item.info.version = edition::final;
        QVERIFY(!item.review_extra_copy(2026));
        QVERIFY(QDir().rename(target, target + "-away"));
        QVERIFY(!current_copy(item, archive));
        QCOMPARE(check_copies(reviewed, archive).first().state, copy_status::unchecked);
        QVERIFY(QDir().mkdir(target));
        QVERIFY(!current_copy(item, archive));
        QVERIFY(QFileInfo::exists(source));
    }

    void recheck_earlier_copies_after_a_long_comparison() {
        QTemporaryDir directory(QDir::current().filePath("reports-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto target = directory.filePath("archive");
        QVERIFY(QDir().mkdir(target));
        QVector<file_match> files;
        for (const auto &name : {QStringLiteral("one.txt"), QStringLiteral("two.txt")}) {
            QFile source(directory.filePath(name));
            QVERIFY(source.open(QIODevice::WriteOnly));
            QVERIFY(source.write(name.toUtf8()) > 0);
            source.close();
            QVERIFY(QFile::copy(source.fileName(), target + '/' + name));
            file_match file;
            file.path = source.fileName();
            file.name = name;
            file.modified = QFileInfo(source).lastModified().toMSecsSinceEpoch();
            file.size = QFileInfo(source).size();
            file.revision = FileManager::file_revision(file.path);
            files.append(file);
        }
        const auto documents = inspect(files, {}, {}, {}, {});
        QCOMPARE(documents.size(), 2);
        const auto reference = archive::inspect_folder(target);
        bool changed = false;
        const auto alter = [&](const QString &path, qint64 count) {
            if (!changed && path == files.back().path && count > 0) {
                QFile first(target + "/one.txt");
                changed = first.open(QIODevice::WriteOnly) && first.write("changed") > 0;
            }
        };
        const auto results = check_copies(documents, reference, {{}, alter});
        QVERIFY(changed);
        QCOMPARE(results.front().state, copy_status::unchecked);
        QCOMPARE(results.back().state, copy_status::exact);
    }

    void no_false_completion() {
        QVERIFY(!has_reference("2024-12-26", "2024"));
        QVERIFY(!has_reference("A-452/23", "452"));
        QVERIFY(!has_reference("Заказ 1452", "452"));
        QVERIFY(has_reference("Счёт №ОФ-52/24", "ОФ-52/24"));
        QCOMPARE(document_kind("фактура"), kind::other);
        const auto invoice = parse("Счёт №452");
        const auto file = document("old.pdf", "Счёт №452");
        QCOMPARE(evaluate(invoice, {}, {file}, true).state(), status::options);
        QCOMPARE(evaluate(invoice, {}, {file, file}).state(), status::found);
        QCOMPARE(evaluate(parse("Счет №452 ООО «Восток»"), {}, {file}).state(), status::options);
        QCOMPARE(evaluate(parse("№452"), {}, {file}).state(), status::options);
        QCOMPARE(evaluate(parse("Договор №9"), {}, {document("x.txt", "См. договор №9")}).state(), status::options);
        QCOMPARE(evaluate(parse("Договор №9"), {}, {document("x.txt", "Акт по договору №9")}).state(), status::missing);
        auto stale = file;
        stale.available = false;
        QCOMPARE(evaluate(invoice, {}, {stale}).state(), status::missing);
        QVERIFY(split_list("   \n;  \r\n").isEmpty());
    }
};
QTEST_GUILESS_MAIN(DocumentReviewTest)
#include "document_review_test.moc"
