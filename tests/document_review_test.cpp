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

    void protect_sensitive_or_ambiguous_reports() {
        reviewed_document item;
        item.in_downloads = item.indexed = true;
        item.copy.state = copy_status::exact;
        item.copy.drives = archive::placement::different_drives;
        const QString name = "отчёт_черновик.txt";
        const QString heading = "Годовой отчёт за 2022 год\n";
        item.info = describe(name, heading + "Проект озеленения");
        QVERIFY(item.review_extra_copy(2026));
        item.file.saved = true;
        QVERIFY(!item.review_extra_copy(2026));
        item.file.saved = false;
        for (const auto &contents : {"Прибыль и убытки. Выручка 300000 руб.", "Заработная плата", "Штатное расписание",
                                     "Табель учёта рабочего времени", "Персональные данные", "УТВЕРЖДАЮ\nДиректор",
                                     "Revenue and expenses", "Personnel", "Salary"}) {
            item.info = describe(name, heading + contents);
            QVERIFY2(item.info.sensitive, contents);
            QVERIFY(!item.review_extra_copy(2026));
        }
        for (const auto &status : {"Не подписан", "Не утверждён", "Not signed", "Not approved"}) {
            item.info = describe(name, heading + status);
            QCOMPARE(item.info.version, edition::unknown);
            QVERIFY(!item.review_extra_copy(2026));
        }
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
    }

    void only_independent_copies_of_unprotected_drafts() {
        QTemporaryDir directory(QDir::current().filePath("reports-XXXXXX"));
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
        QVERIFY(current_copy(item, archive));
        QVERIFY(!item.review_extra_copy(2026));
        item.copy.drives = archive::placement::different_drives;
        item.indexed = true;
        item.protected_location = false;
        QVERIFY(!item.review_extra_copy(2026));
        item.workspaces.clear();
        QVERIFY(item.review_extra_copy(2026));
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
