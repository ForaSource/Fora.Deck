#include <algorithm>
#include <QAccessible>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTest>
#include <QTranslator>
#include <QTreeWidget>

#include "Archive.h"
#include "attachments.h"
#include "DesktopService.h"
#include "DocumentReview.h"
#include "MainWindow.h"
#include "PathHelpers.h"
#include "SearchResults.h"
#include "StorageSurvey.h"

namespace {
bool write_file(const QString &name, const QByteArray &contents) {
    QFile file(name);
    return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
}

void capture(QWidget *widget, const QString &name) {
    const auto directory = qEnvironmentVariable("FORADECK_TEST_CAPTURES");
    if (!directory.isEmpty())
        QVERIFY(widget->grab().save(QDir(directory).filePath(name)));
}

struct fixture {
    QTemporaryDir directory{QDir::current().filePath("organizer-XXXXXX")};
    const QString root = directory.filePath("chosen");
    std::unique_ptr<DesktopService> service;
    std::unique_ptr<MainWindow> window;

    fixture() {
        QDir().mkpath(root);
        QSettings settings(directory.filePath("settings.ini"), QSettings::IniFormat);
        settings.setValue("onboarding/completed", false);
        settings.setValue("appearance/animations", false);
        settings.setValue("appearance/theme", qEnvironmentVariable("FORADECK_TEST_THEME", "dark"));
        const int scale = qEnvironmentVariableIntValue("FORADECK_TEST_SCALE");
        settings.setValue("appearance/text_scale", scale ? scale : 100);
        settings.setValue("shortcuts/global", "");
        settings.setValue("shortcuts/overlay", "");
        settings.setValue("files/mode", "selected");
        settings.setValue("files/roots", QStringList{root});
        settings.setValue("content/enabled", false);
        settings.sync();
    }

    void open() {
        window.reset();
        service.reset();
        service = std::make_unique<DesktopService>(nullptr, directory.path(), directory.filePath("catalog.db"));
        window = std::make_unique<MainWindow>(*service);
        window->resize(1030, 765);
        window->show();
    }
};
}

class OrganizerTest final : public QObject {
    Q_OBJECT
    QTranslator translator;
private slots:
    void initTestCase() {
        if (qEnvironmentVariableIsSet("FORADECK_TEST_TRANSLATION")) {
            QVERIFY(translator.load(qEnvironmentVariable("FORADECK_TEST_TRANSLATION")));
            QVERIFY(qApp->installTranslator(&translator));
        }
    }

    void overview_respects_recent_filters_and_offline_archives() {
        fixture profile;
        const auto folder = profile.root + "/Bills";
        const auto reference = profile.directory.filePath("reference");
        QVERIFY(QDir().mkdir(folder));
        QVERIFY(QDir().mkdir(reference));
        QVERIFY(write_file(folder + "/invoice.pdf", "one"));
        QVERIFY(write_file(reference + "/renamed.pdf", "one"));
        const auto scope = archive::inspect_folder(profile.root);
        const auto target = archive::inspect_folder(reference);
        const auto file = profile.directory.filePath("settings.ini");
        auto last_week = storage_survey::measure(scope);
        QVERIFY(last_week.ready());
        last_week.measured = last_week.measured.addDays(-8);
        QVERIFY(storage_survey::review(file, last_week, true).saved);
        QVERIFY(write_file(folder + "/current.pdf", QByteArray(65536, 'd')));
        QVERIFY(storage_survey::review(file, storage_survey::measure(scope), true).saved);
        profile.open();
        auto &service = *profile.service;
        auto *window = profile.window.get();
        QTRY_VERIFY(service.is_ready() && !service.files->indexing_names());
        archive::save_folders(service.settings, {profile.root}, target, {});
        const auto report =
            archive::compare(scope, target, false, {}, archive::last_check(service.settings, profile.root));
        QVERIFY(report.ready());
        archive::remember_check(service.settings, report);
        QCOMPARE(archive::last_check(service.settings, profile.root).verified, 1);
        QVERIFY(!window->findChild<QWidget *>("overview_page"));
        QVERIFY(!window->findChild<QWidget *>("storage_view"));
        service.navigate("overview");
        auto *recent = window->findChild<QTreeWidget *>("overview_recent");
        auto *changes = window->findChild<QLabel *>("overview_growth");
        auto *checks = window->findChild<QLabel *>("overview_copies");
        auto *add = window->findChild<QPushButton *>("overview_attach");
        auto *storage = window->findChild<QPushButton *>("overview_storage");
        auto *archive_link = window->findChild<QPushButton *>("overview_archive");
        QVERIFY(recent && checks && changes && storage && archive_link && add);
        QTRY_VERIFY(recent->isVisible());
        QTRY_COMPARE(recent->topLevelItemCount(), 2);
        QTRY_VERIFY(changes->isVisible() && changes->text().contains("Bills"));
        QTRY_VERIFY(checks->isVisible() && checks->text().contains("1"));
        QVERIFY(!window->findChild<QLineEdit *>("search_input")->isVisible());
        const auto connected = checks->text();
        QVERIFY(connected.contains(QCoreApplication::translate("Overview", "Last check %1").arg("")));
        add->click();
        QCOMPARE(service.attachments->size(), 1);
        capture(window, "overview.png");
        recent->setMaximumWidth(340);
        QTRY_VERIFY(recent->width() <= 340);
        QTRY_VERIFY(recent->columnWidth(0) >= recent->fontMetrics().horizontalAdvance("current.pdf") + 24);
        recent->setMaximumWidth(QWIDGETSIZE_MAX);
        service.clear_recent();
        QTRY_VERIFY(!recent->isVisible());
        QVERIFY(QDir().rename(reference, reference + "-unplugged"));
        QTRY_VERIFY_WITH_TIMEOUT(checks->text() != connected, 7000);
        QVERIFY(!checks->text().contains(QCoreApplication::translate("Overview", "Last check %1").arg("")));
        storage->click();
        QCOMPARE(service.section(), "storage");
        QTRY_VERIFY(window->findChild<QWidget *>("storage_view")->isVisible());
        QTRY_VERIFY(!checks->isVisible());
        QVERIFY(storage_survey::clear_history(file));
        service.navigate("overview");
        QTRY_VERIFY(checks->isVisible());
        QVERIFY(!changes->isVisible());
        archive_link->click();
        QCOMPARE(service.section(), "archive");
    }

    void document_list_in_the_checked_scope() {
        fixture profile;
        QVERIFY(write_file(profile.root + "/random-name.txt", "Счёт № 452\nООО «Север»\nСогласовано."));
        QVERIFY(write_file(profile.root + "/revision-a.txt", "Договор № 119"));
        QVERIFY(write_file(profile.root + "/revision-b.txt", "Договор № 119, редакция 2"));
        QVERIFY(write_file(profile.root + "/noise.txt", "Акт № 5268"));
        QVERIFY(write_file(profile.directory.filePath("outside.txt"), "Акт № 526"));
        profile.open();
        auto &service = *profile.service;
        QTRY_VERIFY(service.is_ready() && service.files->is_enabled());
        content_settings selected{true, {profile.root}};
        selected.features.photos = false;
        selected.features.video = false;
        service.files->configure(file_search_mode::selected, {profile.root}, {}, selected);
        QTRY_VERIFY_WITH_TIMEOUT(!service.files->indexing_names() && !service.files->indexing_contents() &&
                                     service.files->analysis_progress().ready == 4,
                                 15000);
        service.navigate("organizer");
        auto *window = profile.window.get();
        auto *checklist = window->findChild<QPushButton *>("check_document_list");
        QVERIFY(checklist && checklist->isEnabled());
        checklist->click();
        auto *dialog = window->findChild<QDialog *>("document_checklist");
        QVERIFY(dialog && dialog->isVisible());
        auto *input = dialog->findChild<QPlainTextEdit *>("checklist_input");
        auto *search = dialog->findChild<QPushButton *>("checklist_search");
        auto *rows = dialog->findChild<QTreeWidget *>("checklist_results");
        auto *add = dialog->findChild<QPushButton *>("checklist_attach");
        auto *evidence = dialog->findChild<QLabel *>("checklist_evidence");
        QVERIFY(input && search && rows && add && evidence);
        input->setPlainText("Счет №452 ООО «Север»\nДоговор №119\nАкт №526");
        search->click();
        QTRY_COMPARE(rows->topLevelItemCount(), 3);
        using document_review::status;
        const auto state = [rows](int row) {
            return static_cast<status>(rows->topLevelItem(row)->data(0, Qt::UserRole).toInt());
        };
        QCOMPARE(state(0), status::found);
        QCOMPARE(state(1), status::options);
        QCOMPARE(state(2), status::missing);
        QCOMPARE(rows->topLevelItem(0)->childCount(), 1);
        QCOMPARE(rows->topLevelItem(1)->childCount(), 2);
        QCOMPARE(rows->topLevelItem(2)->childCount(), 0);
        rows->setCurrentItem(rows->topLevelItem(0));
        QVERIFY(evidence->text().contains("452") && evidence->text().contains("random-name.txt"));
        QTRY_VERIFY(add->visibleRegion().contains(add->rect().center()));
        capture(dialog, "checklist.png");
        QCOMPARE(service.attachments->size(), 0);
        add->click();
        QCOMPARE(service.attachments->size(), 1);
        rows->setCurrentItem(rows->topLevelItem(1));
        QVERIFY(!add->isEnabled());
        rows->setCurrentItem(rows->topLevelItem(1)->child(1));
        add->click();
        QCOMPARE(service.attachments->size(), 2);
        rows->setCurrentItem(rows->topLevelItem(2));
        QVERIFY(!add->isEnabled());
        input->setPlainText("Акт №526");
        QCOMPARE(rows->topLevelItemCount(), 0);
        search->click();
        input->setPlainText("Договор №119");
        search->click();
        QTRY_COMPARE(rows->topLevelItemCount(), 1);
        QCOMPARE(state(0), status::options);
        service.files->configure(file_search_mode::off);
        QCOMPARE(rows->topLevelItemCount(), 0);
        QVERIFY(!search->isEnabled() && !add->isEnabled());
    }

    void order_checklist_distinguishes_variants_and_lookalikes() {
        fixture profile;
        const QMap<QString, QByteArray> documents{
            {"doc1.txt", "Договор №19 по заказу №452\nООО «Море»"},
            {"doc2.txt", "Счёт №120 по заказу №452\nООО «Море»"},
            {"doc3.txt", "Счёт №120 по заказу №452\nООО «Море»\nРедакция 2"},
            {"doc4.txt", "Счёт №455.1\nООО «Море»"},
            {"doc5.txt", "Договор №456‑А"},
            {"doc6.txt", "Акт №457 / 24"},
            {"Счёт №889.txt", "Счёт №458\nООО «Море»"},
            {"letter.txt", "Счёт №459 просим прислать до пятницы."},
            {"todo.txt", "Счёт №460\nДоговор №9412\nАкт №17"},
            {"void.txt", "Счёт №462 аннулирован. Действующий счёт №9013."},
            {"party.txt", "Счёт №472\nАО «Север»"},
            {"role.txt", "Счёт №473\nПоставщик ООО «Север»\nПокупатель ООО «Юг»"}};
        for (auto it = documents.cbegin(); it != documents.cend(); ++it)
            QVERIFY(write_file(profile.root + '/' + it.key(), it.value()));
        profile.open();
        auto &service = *profile.service;
        QTRY_VERIFY(service.is_ready() && service.files->is_enabled());
        content_settings selected{true, {profile.root}};
        selected.features.photos = false;
        selected.features.video = false;
        service.files->configure(file_search_mode::selected, {profile.root}, {}, selected);
        QTRY_VERIFY_WITH_TIMEOUT(!service.files->indexing_names() && !service.files->indexing_contents() &&
                                     service.files->analysis_progress().ready == documents.size(),
                                 15000);
        service.navigate("organizer");
        auto *checklist = profile.window->findChild<QPushButton *>("check_document_list");
        QVERIFY(checklist && checklist->isEnabled());
        checklist->click();
        auto *dialog = profile.window->findChild<QDialog *>("document_checklist");
        QVERIFY(dialog && dialog->isVisible());
        auto *input = dialog->findChild<QPlainTextEdit *>("checklist_input");
        auto *search = dialog->findChild<QPushButton *>("checklist_search");
        auto *rows = dialog->findChild<QTreeWidget *>("checklist_results");
        auto *add = dialog->findChild<QPushButton *>("checklist_attach");
        QVERIFY(input && search && rows && add);
        using document_review::status;
        const auto state = [rows](int row) {
            return static_cast<status>(rows->topLevelItem(row)->data(0, Qt::UserRole).toInt());
        };
        input->setPlainText("по заказу 452 нужны договор, счёт и акт");
        search->click();
        QTRY_COMPARE(rows->topLevelItemCount(), 3);
        QCOMPARE(state(0), status::found);
        QCOMPARE(state(1), status::options);
        QCOMPARE(state(2), status::missing);
        QCOMPARE(rows->topLevelItem(0)->childCount(), 1);
        QCOMPARE(rows->topLevelItem(0)->child(0)->text(0), "doc1.txt");
        QCOMPARE(rows->topLevelItem(1)->childCount(), 2);
        capture(dialog, "order-checklist.png");
        input->setPlainText("Счёт №455\nДоговор №456\nАкт №457\nСчёт №458\nСчёт №459\nСчёт №460\nСчёт №462\n"
                            "Счёт №472 ООО «Север»\nСчёт №473 Покупатель ООО «Север»");
        search->click();
        QTRY_COMPARE(rows->topLevelItemCount(), 9);
        for (int index = 0; index < rows->topLevelItemCount(); ++index) {
            auto *row = rows->topLevelItem(index);
            QVERIFY2(state(index) != status::found, qPrintable(row->text(0)));
            rows->setCurrentItem(row);
            QVERIFY(!add->isEnabled());
        }
        QCOMPARE(service.attachments->size(), 0);
    }

    void related_documents_reports_and_corrections() {
        fixture profile;
        const auto report = profile.root + "/random-name.txt";
        const auto archive_path = profile.directory.filePath("reference");
        QVERIFY(write_file(report, "Годовой отчёт за 2022 год\nВ сравнении с 2021 прибыль выросла."));
        QVERIFY(write_file(profile.root + "/contract.txt", "Договор №9134\nООО «Море»"));
        QVERIFY(write_file(profile.root + "/bill.txt", "Счёт №401 по договору №9134\nООО «Море»"));
        QVERIFY(write_file(profile.root + "/wrong.txt", "Акт №402 по договору №9134\nООО «Север»"));
        QVERIFY(QDir().mkdir(archive_path));
        QVERIFY(QFile::copy(report, archive_path + "/a different name.txt"));
        profile.open();
        auto &service = *profile.service;
        auto *window = profile.window.get();
        QTRY_VERIFY(service.is_ready() && service.files->is_enabled());
        archive::save_folders(service.settings, {}, archive::inspect_folder(archive_path), {});
        content_settings selected{true, {profile.root}};
        selected.features.photos = false;
        selected.features.video = false;
        service.files->configure(file_search_mode::selected, {profile.root}, {}, selected);
        QTRY_VERIFY_WITH_TIMEOUT(!service.files->indexing_names() && !service.files->indexing_contents() &&
                                     service.files->analysis_progress().ready == 4,
                                 15000);
        service.navigate("organizer");
        auto *button = window->findChild<QPushButton *>("review_reports");
        QVERIFY(button && button->isEnabled());
        button->click();
        QPointer<QDialog> dialog = window->findChild<QDialog *>("report_review");
        QVERIFY(dialog && dialog->isVisible());
        auto *list = dialog->findChild<QTreeWidget *>("review_documents");
        auto *evidence = dialog->findChild<QLabel *>("report_evidence");
        auto *year = dialog->findChild<QSpinBox *>("report_year");
        auto *correct = dialog->findChild<QPushButton *>("correct_report_year");
        auto *check = dialog->findChild<QPushButton *>("check_report_copies");
        QVERIFY(list && evidence && year && correct && check);
        QTRY_COMPARE(list->topLevelItemCount(), 1);
        QCOMPARE(list->topLevelItem(0)->text(0), "random-name.txt");
        QCOMPARE(year->value(), 2022);
        QVERIFY(evidence->text().contains("отчёт за 2022"));
        year->setValue(2020);
        correct->click();
        QCOMPARE(list->topLevelItem(0)->text(1), "2020");
        capture(dialog, "report-period.png");
        const auto unchecked = list->topLevelItem(0)->text(3);
        QVERIFY(check->isEnabled());
        check->click();
        auto *confirm = dialog->findChild<QDialog *>("confirm_report_comparison");
        QVERIFY(confirm && confirm->property("foradeckPluginProtected").toBool());
        confirm->accept();
        QTRY_VERIFY(check->isEnabled());
        QVERIFY(list->topLevelItem(0)->text(3) != unchecked);
        QVERIFY(dialog->findChild<QLabel *>("review_suggestion"));
        QVERIFY(QDir().rename(archive_path, archive_path + "-offline"));
        QTRY_COMPARE_WITH_TIMEOUT(list->topLevelItem(0)->text(3), unchecked, 7000);
        dialog->accept();
        QTRY_VERIFY(!dialog);
        button->click();
        dialog = window->findChild<QDialog *>("report_review");
        QVERIFY(dialog);
        list = dialog->findChild<QTreeWidget *>("review_documents");
        QTRY_COMPARE(list->topLevelItemCount(), 1);
        QCOMPARE(list->topLevelItem(0)->text(1), "2020");
        dialog->findChild<QPushButton *>("reset_report_year")->click();
        QTRY_COMPARE(list->topLevelItemCount(), 1);
        QCOMPARE(list->topLevelItem(0)->text(1), "2022");
        dialog->accept();
        QTRY_VERIFY(!dialog);
        auto *checklist = window->findChild<QPushButton *>("check_document_list");
        QVERIFY(checklist && checklist->isEnabled());
        checklist->click();
        auto *input = window->findChild<QPlainTextEdit *>("checklist_input");
        auto *search = window->findChild<QPushButton *>("checklist_search");
        auto *rows = window->findChild<QTreeWidget *>("checklist_results");
        auto *related = window->findChild<QPushButton *>("checklist_related");
        QVERIFY(input && search && rows && related);
        input->setPlainText("Договор №9134");
        search->click();
        QTRY_COMPARE(rows->topLevelItemCount(), 1);
        QCOMPARE(rows->topLevelItem(0)->childCount(), 1);
        rows->setCurrentItem(rows->topLevelItem(0)->child(0));
        QVERIFY(related->isEnabled());
        related->click();
        auto *matches = window->findChild<QDialog *>("related_documents");
        QVERIFY(matches && matches->isVisible());
        auto *documents = matches->findChild<QTreeWidget *>("review_documents");
        QVERIFY(documents);
        QTRY_COMPARE(documents->topLevelItemCount(), 1);
        QCOMPARE(documents->topLevelItem(0)->text(0), "bill.txt");
        QVERIFY(matches->findChild<QLabel *>("report_evidence")->text().contains("9134"));
        capture(matches, "related-documents.png");
        auto *description = matches->findChild<QLabel *>("review_scope");
        QVERIFY(description && description->text().contains("9134"));
        service.files->configure(file_search_mode::off, {}, {});
        QTRY_COMPARE(documents->topLevelItemCount(), 0);
        QVERIFY(!description->text().contains("9134"));
        QVERIFY(!matches->findChild<QLabel *>("report_evidence")->text().contains("9134"));
    }

    void renaming_a_tag_keeps_smart_folder_boundaries() {
        fixture profile;
        const auto folder = profile.root + "/incoming";
        QVERIFY(QDir().mkpath(folder));
        const auto included = folder + "/2026-a.txt";
        const auto excluded = folder + "/2026-b.txt";
        const auto outside = profile.root + "/2026-c.txt";
        for (const auto &path : {included, excluded, outside})
            QVERIFY(write_file(path, "2026"));
        profile.open();
        auto &service = *profile.service;
        QTRY_VERIFY(service.is_ready() && service.files->is_enabled());
        service.save_tag({}, "work");
        QTRY_VERIFY(service.catalog().tags.contains("work"));
        for (const auto &path : {included, excluded, outside})
            service.files->update_metadata(path, {"work"}, false);
        file_collection rule;
        rule.folder = normalized_path(folder);
        rule.excluded.insert(normalized_path(excluded));
        rule.target = file_search_target::names;
        service.save_filter({0, "Orders", "#work 2026*", "library", {}, 0, Qt::AscendingOrder, rule});
        QTRY_COMPARE(service.catalog().filters.size(), 1);
        const auto saved = service.catalog().filters.front();
        service.apply_filter(saved);
        auto *results = profile.window->findChild<SearchResults *>("file_list");
        QVERIFY(results);
        QTRY_COMPARE(results->result_count(), 1);
        QCOMPARE(normalized_path(results->selected_file_entry().path), normalized_path(included));
        service.save_tag("work", "orders");
        QTRY_COMPARE(service.filter.text(), "#orders 2026*");
        QTRY_COMPARE(service.catalog().filters.front().query, "#orders 2026*");
        QCOMPARE(service.active_collection(), saved.id);
        QTRY_COMPARE(results->result_count(), 1);
        service.remove_tag("orders");
        QTRY_COMPARE(service.catalog().filters.front().query.trimmed(), "2026*");
        QCOMPARE(service.active_collection(), saved.id);
        QTRY_COMPARE(results->result_count(), 1);
        QCOMPARE(normalized_path(results->selected_file_entry().path), normalized_path(included));
        auto invalid = saved;
        invalid.query = profile.directory.path();
        service.apply_filter(invalid);
        QCOMPARE(service.filter.text().trimmed(), "2026*");
        QCOMPARE(service.collection_options(), rule);
    }

    void overlapping_searches_and_live_changes() {
        fixture profile;
        const auto first = profile.root + "/order-452-a.txt";
        const auto second = profile.root + "/order-452-b.txt";
        const auto third = profile.root + "/order-452-c.txt";
        QVERIFY(write_file(first, "one"));
        QVERIFY(write_file(second, "two"));
        QVERIFY(write_file(profile.root + "/order-452-extra.md", "wrong type"));
        QVERIFY(write_file(profile.directory.filePath("order-452-outside.txt"), "not connected"));
        profile.open();
        auto &service = *profile.service;
        auto *window = profile.window.get();
        QTRY_VERIFY(service.is_ready() && service.files->is_enabled());
        service.set_searching_files(true);
        service.set_file_target(file_search_target::names);
        auto *line = window->findChild<QLineEdit *>("search_input");
        auto *results = window->findChild<SearchResults *>("file_list");
        auto *save = window->findChild<QPushButton *>("save_search");
        QVERIFY(line && save && results);
        line->setText("452");
        QTRY_COMPARE(results->result_count(), 3);
        save->click();
        QPointer<QDialog> dialog = window->findChild<QDialog *>("collection_editor");
        QVERIFY(dialog && dialog->isVisible());
        auto *title = dialog->findChild<QLineEdit *>("collection_name");
        auto *extensions = dialog->findChild<QLineEdit *>("collection_formats");
        auto *preview = dialog->findChild<QTreeWidget *>("collection_preview");
        auto *scope = dialog->findChild<QComboBox *>("collection_folder");
        QVERIFY(title && extensions && preview && scope);
        title->setText("Заказ 452");
        extensions->setText(".TXT");
        scope->setCurrentIndex(scope->findData(normalized_path(profile.root)));
        QCOMPARE(scope->currentData().toString(), normalized_path(profile.root));
        QCOMPARE(scope->toolTip(), scope->currentText().toHtmlEscaped());
        QTRY_COMPARE(preview->topLevelItemCount(), 2);
        capture(dialog, "collection-editor.png");
        auto *buttons = dialog->findChild<QDialogButtonBox *>();
        QVERIFY(buttons);
        buttons->button(QDialogButtonBox::Save)->click();
        QTRY_VERIFY(!dialog);
        QTRY_COMPARE(service.catalog().filters.size(), 1);
        const auto order = service.catalog().filters.first();
        QVERIFY(order.id && order.collection);
        QTRY_COMPARE(service.active_collection(), order.id);
        QTRY_COMPARE(results->result_count(), 2);
        auto other = order;
        other.id = 0;
        other.name = "Счета";
        service.save_filter(other);
        QTRY_COMPARE(service.catalog().filters.size(), 2);
        service.exclude_collection_file(first);
        QTRY_COMPARE(results->result_count(), 1);
        QTRY_COMPARE(normalized_path(service.selected_file()), normalized_path(second));
        QVERIFY(write_file(third, "three"));
        QTRY_COMPARE_WITH_TIMEOUT(results->result_count(), 2, 15000);
        const auto &items = service.catalog().filters;
        service.apply_filter(items.front().id == order.id ? items.back() : items.front());
        QTRY_COMPARE(results->result_count(), 3);
        QVERIFY(!service.files->content_available());
        line->setText("452-c");
        QTRY_COMPARE(service.active_collection(), 0);
#if QT_CONFIG(accessibility)
        const auto active = QAccessible::isActive();
        QAccessible::setActive(true);
        const auto restore = qScopeGuard([&] { QAccessible::setActive(active); });
#endif
        service.navigate("organizer");
        auto *list = window->findChild<QTreeWidget *>("collection_list");
        auto *pause = window->findChild<QPushButton *>("pause_collection");
        auto *open = window->findChild<QPushButton *>("open_collection");
        QVERIFY(list && pause && open);
        QCOMPARE(list->topLevelItemCount(), 2);
        QCOMPARE(list->currentItem(), list->topLevelItem(0));
#if QT_CONFIG(accessibility)
        auto *accessible = QAccessible::queryAccessibleInterface(list);
        QVERIFY(accessible && accessible->tableInterface());
        auto *cell = accessible->tableInterface()->cellAt(0, 0);
        QVERIFY(cell && !cell->rect().isEmpty());
        QCOMPARE(cell->text(QAccessible::Name), list->currentItem()->text(0));
#endif
        for (int row = 0; row < list->topLevelItemCount(); ++row)
            if (list->topLevelItem(row)->data(0, Qt::UserRole).toLongLong() == order.id)
                list->setCurrentItem(list->topLevelItem(row));
        capture(window, "organizer.png");
        pause->click();
        QTRY_VERIFY(!open->isEnabled());
        auto *edit = window->findChild<QPushButton *>("edit_collection");
        QVERIFY(edit && edit->isEnabled());
        edit->click();
        dialog = window->findChild<QDialog *>("collection_editor");
        QVERIFY(dialog && dialog->isVisible());
        auto *excluded = dialog->findChild<QListWidget *>("collection_excluded");
        QVERIFY(excluded && excluded->currentItem());
        QCOMPARE(excluded->count(), 1);
        QCOMPARE(excluded->currentItem()->data(Qt::UserRole).toString(), normalized_path(first));
        dialog->reject();
        QTRY_VERIFY(!dialog);
        profile.open();
        QTRY_VERIFY(profile.service->is_ready());
        profile.service->navigate("organizer");
        const auto stored = profile.service->catalog().filters;
        const auto saved = std::ranges::find(stored, order.id, &saved_filter::id);
        QVERIFY(saved != stored.cend() && saved->collection && saved->collection->paused);
        QVERIFY(saved->collection->excluded.contains(normalized_path(first)));
        QCOMPARE(saved->collection->extensions, QSet<QString>{"txt"});
        QCOMPARE(profile.service->settings.value("files/roots").toStringList(), QStringList{profile.root});
        QVERIFY(!profile.service->files->content_available());
        QVERIFY(QFileInfo::exists(first) && QFileInfo::exists(second) && QFileInfo::exists(third));
    }
};
QTEST_MAIN(OrganizerTest)
#include "organizer_test.moc"
