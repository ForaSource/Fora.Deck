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
#include <QSignalSpy>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTest>
#include <QTimeZone>
#include <QTranslator>
#include <QTreeWidget>

#include "Archive.h"
#include "attachments.h"
#include "desktop_fixture.h"
#include "DesktopService.h"
#include "DocumentReview.h"
#include "FileQuery.h"
#include "MainWindow.h"
#include "PathHelpers.h"
#include "PluginCatalog.h"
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
    const QString root = checked_fixture_path(directory) + "/chosen";
    std::unique_ptr<DesktopService> service;
    std::unique_ptr<MainWindow> window;

    fixture() {
        if (!QDir().mkpath(root))
            throw std::runtime_error("Cannot create the temporary organizer root");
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
        if (settings.status() != QSettings::NoError)
            throw std::runtime_error("Cannot initialize the temporary organizer profile");
    }

    void open() {
        window.reset();
        service.reset();
        service = std::make_unique<DesktopService>(nullptr, checked_fixture_path(directory),
                                                   directory.filePath("catalog.db"), nullptr, fixture_environment());
        install_fixture_monitor(*service);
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
    void saved_rules_choose_their_own_query_syntax() {
        const auto old = file_collection::parse(
            R"({"target":"names","folder":"","extensions":[],"excluded":[],"sort":0,"paused":false,"pictures":false})");
        QVERIFY(!old.expressions);
        QCOMPARE(file_collection::parse(old.serialize()), old);
        QVERIFY(old.accepts_query("invoice OR"));
        const auto current = file_collection::parse(file_collection{}.serialize());
        QVERIFY(current.expressions);
        QVERIFY(!current.accepts_query("invoice OR"));
        QVERIFY(current.accepts_query("(video: OR audio:) size:>50MB"));
        QVERIFY(!current.accepts_query("#work ~/"));
        const QString query = "video: OR report";
        const auto previous = search_query::parse_file_expression(query, {}, old.expressions);
        QCOMPARE(previous.branches.first().text, query);
        const auto modern = search_query::parse_file_expression(query, {}, current.expressions);
        QCOMPARE(modern.branches.size(), 2);
        QCOMPARE(modern.with_filter("#work"), QString("(video: OR report) AND #work"));
    }

    void smart_folder_reevaluates_the_original_relative_period() {
        using namespace search_query;
        const QString query = "Видео за последний месяц, где мы обсуждали экзамены #work";
        const auto rule = file_collection::parse(file_collection{}.serialize());
        QVERIFY(rule.accepts_query(query));
        const auto renamed = rewrite_file_tag(query, "work", "study");
        QCOMPARE(renamed, QString("Видео за последний месяц, где мы обсуждали экзамены #study"));
        const auto zone = QTimeZone::utc();
        const QDateTime first(QDate(2024, 3, 31), QTime(12, 0), zone);
        const QDateTime next(QDate(2024, 4, 1), QTime(12, 0), zone);
        const auto saved = parse_file_expression(query, first, rule.expressions);
        const auto reopened = parse_file_expression(renamed, next, rule.expressions);
        QCOMPARE(saved.filters.size(), 3);
        QCOMPARE(reopened.filters.size(), 3);
        const auto at_noon = [&](QDate date) { return QDateTime(date, QTime(12, 0), zone).toMSecsSinceEpoch(); };
        QCOMPARE(saved.filters[1].period.from_ms, at_noon(QDate(2024, 2, 29)));
        QCOMPARE(reopened.filters[1].period.from_ms, at_noon(QDate(2024, 3, 1)));
        QCOMPARE(reopened.filters[1].period.until_ms, next.toMSecsSinceEpoch() + 1);
        QCOMPARE(reopened.without_filters(), QString("мы обсуждали экзамены"));
        const auto old = parse_file_expression(query, next, false);
        QCOMPARE(old.branches.size(), 1);
        QVERIFY(old.branches.first().conditions.isEmpty());
        QCOMPARE(old.branches.first().text, query);
    }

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
        auto *recent = window->findChild<QListWidget *>("overview_recent");
        auto *changes = window->findChild<QLabel *>("overview_growth");
        auto *checks = window->findChild<QLabel *>("overview_copies");
        auto *add = window->findChild<QPushButton *>("overview_attach");
        auto *storage = window->findChild<QPushButton *>("overview_storage");
        auto *archive_link = window->findChild<QPushButton *>("overview_archive");
        QVERIFY(recent && checks && changes && storage && archive_link && add);
        QTRY_VERIFY(recent->isVisible());
        QTRY_COMPARE(recent->count(), 2);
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
        QTRY_VERIFY(recent->visualItemRect(recent->item(0)).width() >=
                    recent->fontMetrics().horizontalAdvance("current.pdf") + 24);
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

    void reset_withdraws_unchecked_important_folders() {
        fixture profile;
        profile.open();
        auto &service = *profile.service;
        QTRY_VERIFY(service.is_ready() && !service.files->indexing_names() && !service.profile_busy());
        service.settings.setValue("archive/important", QStringList{profile.root});
        service.navigate("overview");
        auto *checks = profile.window->findChild<QLabel *>("overview_copies");
        QVERIFY(checks);
        QTRY_VERIFY(checks->isVisible() && checks->text().contains(QDir::toNativeSeparators(profile.root)));
        QVERIFY(service.reset_settings());
        QVERIFY(service.restart_required());
        QVERIFY(!checks->isVisible());
        QVERIFY(checks->text().isEmpty());
        QCoreApplication::processEvents();
        QVERIFY(!checks->isVisible());
    }

    void overview_shows_thumbnails_and_reflows_without_losing_selection() {
        fixture profile;
        const auto photos = profile.root + "/Photos";
        QVERIFY(QDir().mkdir(photos));
        const QList<QColor> colors{"#249799", "#E38861", "#4765C0", "#9E487E", "#508854"};
        for (int i = 0; i < colors.size(); ++i) {
            QImage image(192, 108, QImage::Format_RGB32);
            image.fill(colors.at(i));
            QVERIFY(image.save(photos + QString("/%1-landscape.png").arg(i)));
        }
        profile.open();
        auto &service = *profile.service;
        auto *window = profile.window.get();
        QTRY_VERIFY(service.is_ready() && !service.files->indexing_names());
        window->resize(2300, 1000);
        service.navigate("overview");
        auto *recent = window->findChild<QListWidget *>("overview_recent");
        QVERIFY(recent);
        QTRY_COMPARE(recent->count(), colors.size());
        QTRY_COMPARE(recent->flow(), QListView::LeftToRight);
        const auto loaded = [&] {
            if (recent->count() != colors.size())
                return false;
            for (int i = 0; i < recent->count(); ++i) {
                const auto *item = recent->item(i);
                const auto image = item->icon().pixmap(32, 32).toImage();
                if (image.isNull() ||
                    image.pixelColor(image.rect().center()) != colors.at(item->text().left(1).toInt()))
                    return false;
            }
            return true;
        };
        QTRY_VERIFY(loaded());
        const auto visible = [&] {
            for (int i = 0; i < recent->count(); ++i) {
                const auto rect = recent->visualItemRect(recent->item(i));
                if (rect.isEmpty() || !recent->viewport()->rect().contains(rect))
                    return false;
            }
            return true;
        };
        QTRY_VERIFY(visible());
        const auto drives = storage_survey::volumes();
        const auto available = std::ranges::count_if(drives, [](const auto &drive) { return drive.total > 0; });
        const auto cards = [&] { return window->findChildren<QAbstractButton *>("storage_volume_card"); };
        QTRY_COMPARE(cards().size(), available);
        for (auto *card : cards()) {
            QVERIFY(card->isVisible());
            QVERIFY(!card->accessibleName().isEmpty());
            QVERIFY(!card->accessibleDescription().isEmpty());
        }
        recent->setCurrentRow(3);
        const auto selection = recent->currentItem()->text();
        capture(window, "overview-gallery.png");
        auto *recent_link = window->findChild<QPushButton *>("overview_organizer");
        auto *drive_link = window->findChild<QPushButton *>("overview_storage");
        QVERIFY(recent_link && drive_link);
        const auto gap = [](QWidget *header, QWidget *next) {
            return next->mapToGlobal(QPoint{}).y() - header->mapToGlobal(QPoint(0, header->height())).y();
        };
        QVERIFY(gap(recent_link, recent) <= recent->fontMetrics().height());
        if (available)
            QVERIFY(gap(drive_link, cards().first()) <= recent->fontMetrics().height());
        window->resize(820, 765);
        QTRY_COMPARE(recent->flow(), QListView::TopToBottom);
        if (available)
            QTRY_VERIFY(window->rect().contains(cards().first()->mapTo(window, cards().first()->rect().topRight())));
        QTRY_VERIFY(visible());
        QCOMPARE(recent->currentItem()->text(), selection);
        capture(window, "overview-compact.png");
        service.files->set_recent_filter({photos}, 0);
        QCOMPARE(recent->count(), 0);
        QVERIFY(!recent->isVisible());
        service.files->set_recent_filter({}, 0);
        QTRY_VERIFY(loaded());
        service.files->configure(file_search_mode::off);
        QCOMPARE(recent->count(), 0);
        QVERIFY(!recent->isVisible());
    }

    void document_list_in_the_checked_scope() {
        fixture profile;
        QVERIFY(write_file(profile.root + "/random-name.txt", "Счёт № 452\nООО «Север»\nСогласовано."));
        QVERIFY(write_file(profile.root + "/revision-a.txt", "Договор № 119"));
        QVERIFY(write_file(profile.root + "/revision-b.txt", "Договор № 119, редакция 2"));
        QVERIFY(write_file(profile.root + "/noise.txt", "Акт № 5268"));
        QVERIFY(write_file(profile.directory.filePath("outside.txt"), "Акт № 526"));
        // A second invoice numbered 452 would be a legitimate alternative to the content-only match below.
        for (const auto *name :
             {"Invoice #713.txt", "Report yesterday final.txt", "Report  final.txt", "Report final.txt"})
            QVERIFY(write_file(profile.root + '/' + name, "Document"));
        QVERIFY(write_file(profile.directory.filePath("Invoice #713.txt"), "Outside"));
        profile.open();
        auto &service = *profile.service;
        QTRY_VERIFY(service.is_ready() && service.files->is_enabled());
        content_settings selected{true, {profile.root}};
        selected.features.photos = false;
        selected.features.video = false;
        service.files->configure(file_search_mode::selected, {profile.root}, {}, selected);
        QTRY_VERIFY_WITH_TIMEOUT(!service.files->indexing_names() && !service.files->indexing_contents() &&
                                     service.files->analysis_progress().ready == 8,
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
        input->setPlainText("Invoice #713.txt\nReport yesterday final.txt\n\"Report  final.txt\"");
        search->click();
        QTRY_COMPARE(rows->topLevelItemCount(), 3);
        for (int i = 0; i < 3; ++i) {
            QCOMPARE(state(i), status::found);
            QCOMPARE(rows->topLevelItem(i)->childCount(), 1);
        }
        rows->setCurrentItem(rows->topLevelItem(2));
        QVERIFY(evidence->text().contains("Report  final.txt"));
        QVERIFY(rows->topLevelItem(2)->child(0)->toolTip(0).contains("Report  final.txt"));
        auto generation = std::make_shared<std::atomic<quint64>>(1);
        QVector<file_match> exact;
        QObject receiver;
        service.files->search_exact_name(
            "Report  final.txt", 1, &receiver, [&](quint64, QVector<file_match> hits) { exact = std::move(hits); },
            generation, {}, 1);
        QTRY_COMPARE(exact.size(), 1);
        QCOMPARE(exact.constFirst().name, "Report  final.txt");
        service.files->configure(file_search_mode::off);
        QCOMPARE(rows->topLevelItemCount(), 0);
        QVERIFY(!search->isEnabled() && !add->isEnabled());
    }

    void checklist_accepts_mixed_numbers_types_and_parties() {
        fixture profile;
        const QMap<QString, QByteArray> documents{
            {"one.txt", "Счёт №452\nООО «Море»"},         {"two.txt", "Акт выполненных работ №17\nООО «Море»"},
            {"three.txt", "Договор №19\nООО «Восток»"},   {"four.txt", "Договор №20\nООО «Запад»"},
            {"five.txt", "Invoice #899\nCustomer North"}, {"six.txt", "Счёт №445\nНе оплачивать. Ошибочно выставлен."}};
        for (auto it = documents.cbegin(); it != documents.cend(); ++it)
            QVERIFY(write_file(profile.root + '/' + it.key(), it.value()));
        profile.open();
        auto &service = *profile.service;
        QTRY_VERIFY(service.is_ready() && service.files->is_enabled());
        content_settings selected{true, {profile.root}};
        selected.features.photos = selected.features.video = false;
        service.files->configure(file_search_mode::selected, {profile.root}, {}, selected);
        QTRY_VERIFY_WITH_TIMEOUT(!service.files->indexing_names() && !service.files->indexing_contents() &&
                                     service.files->analysis_progress().ready == documents.size(),
                                 15000);
        service.navigate("organizer");
        auto *window = profile.window.get();
        auto *checklist = window->findChild<QPushButton *>("check_document_list");
        QVERIFY(checklist && checklist->isEnabled());
        checklist->click();
        auto *input = window->findChild<QPlainTextEdit *>("checklist_input");
        auto *search = window->findChild<QPushButton *>("checklist_search");
        auto *rows = window->findChild<QTreeWidget *>("checklist_results");
        auto *add = window->findChild<QPushButton *>("checklist_attach");
        auto *evidence = window->findChild<QLabel *>("checklist_evidence");
        QVERIFY(input && search && rows && add && evidence);
        input->setPlainText("Счёт №452\nАкт\nДоговор ООО «Восток»\nInvoice Customer North\nСчёт №445");
        search->click();
        QTRY_COMPARE(rows->topLevelItemCount(), 5);
        const QStringList expected{"one.txt", "two.txt", "three.txt", "five.txt", "six.txt"};
        using document_review::status;
        for (int i = 0; i < expected.size(); ++i) {
            auto *row = rows->topLevelItem(i);
            rows->setCurrentItem(row);
            QCOMPARE(row->data(0, Qt::UserRole).toInt(), int(i ? status::options : status::found));
            QCOMPARE(add->isEnabled(), i == 0);
            QCOMPARE(row->childCount(), 1);
            QCOMPARE(row->child(0)->text(0), expected.at(i));
            rows->setCurrentItem(row->child(0));
            QVERIFY(add->isEnabled());
            QVERIFY(evidence->text().contains(expected.at(i)));
        }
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

    void reset_year_keeps_the_reviewed_report_selected() {
        fixture profile;
        QVERIFY(write_file(profile.root + "/one.txt", "Отчёт за 2020 год\nВыполнены все работы."));
        QVERIFY(write_file(profile.root + "/two.txt", "Отчёт за 2024 год\nЗадолженность отсутствует."));
        profile.open();
        auto &service = *profile.service;
        QTRY_VERIFY(service.is_ready() && service.files->is_enabled());
        content_settings selected{true, {profile.root}};
        selected.features.photos = selected.features.video = false;
        service.files->configure(file_search_mode::selected, {profile.root}, {}, selected);
        QTRY_VERIFY_WITH_TIMEOUT(!service.files->indexing_names() && !service.files->indexing_contents() &&
                                     service.files->analysis_progress().ready == 2,
                                 15000);
        service.navigate("organizer");
        auto *window = profile.window.get();
        auto *button = window->findChild<QPushButton *>("review_reports");
        QVERIFY(button && button->isEnabled());
        button->click();
        auto *list = window->findChild<QTreeWidget *>("review_documents");
        auto *year = window->findChild<QSpinBox *>("report_year");
        auto *correct = window->findChild<QPushButton *>("correct_report_year");
        auto *reset = window->findChild<QPushButton *>("reset_report_year");
        auto *evidence = window->findChild<QLabel *>("report_evidence");
        QVERIFY(list && year && correct && reset && evidence);
        QTRY_COMPARE(list->topLevelItemCount(), 2);
        list->setCurrentItem(list->topLevelItem(1));
        QCOMPARE(list->currentItem()->text(0), "two.txt");
        QCOMPARE(year->value(), 2024);
        year->setValue(2019);
        correct->click();
        QCOMPARE(list->currentItem()->text(0), "two.txt");
        QCOMPARE(list->currentItem()->text(1), "2019");
        QVERIFY(reset->isEnabled());
        reset->click();
        QTRY_COMPARE(list->topLevelItemCount(), 2);
        QCOMPARE(list->currentItem()->text(0), "two.txt");
        QCOMPARE(year->value(), 2024);
        QVERIFY(!reset->isEnabled());
        QVERIFY(evidence->text().contains("Отчёт за 2024"));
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

    void queued_exclusions_survive_pause_and_a_stale_editor() {
        fixture profile;
        const auto first = profile.root + "/order-452-a.txt";
        const auto second = profile.root + "/order-452-b.txt";
        QVERIFY(write_file(first, "one"));
        QVERIFY(write_file(second, "two"));
        profile.open();
        auto &service = *profile.service;
        QTRY_VERIFY(service.is_ready() && service.files->is_enabled());
        service.save_filter({0, "Orders", "452", "library", {}, 0, Qt::AscendingOrder, file_collection{}});
        QTRY_COMPARE(service.catalog().filters.size(), 1);
        const auto current = [&] { return service.catalog().filters.front(); };
        service.apply_filter(current());
        auto *results = profile.window->findChild<SearchResults *>("file_list");
        QVERIFY(results);
        QTRY_COMPARE(results->result_count(), 2);

        // A busy catalog worker may not publish the exclusion until after the next UI action.
        service.exclude_collection_file(first);
        service.navigate("organizer");
        auto *pause = profile.window->findChild<QPushButton *>("pause_collection");
        auto *open = profile.window->findChild<QPushButton *>("open_collection");
        auto *edit = profile.window->findChild<QPushButton *>("edit_collection");
        QVERIFY(pause && open && edit && pause->isEnabled());
        pause->click();
        QTRY_VERIFY(current().collection->paused);
        QVERIFY(current().collection->excluded.contains(normalized_path(first)));
        pause->click();
        QTRY_VERIFY(open->isEnabled());
        open->click();
        QTRY_COMPARE(results->result_count(), 1);
        QCOMPARE(normalized_path(service.selected_file()), normalized_path(second));

        const auto before = current();
        service.exclude_collection_file(second);
        service.navigate("organizer");
        edit->click();
        QPointer<QDialog> dialog = profile.window->findChild<QDialog *>("collection_editor");
        QVERIFY(dialog && dialog->isVisible());
        auto *title = dialog->findChild<QLineEdit *>("collection_name");
        auto *buttons = dialog->findChild<QDialogButtonBox *>();
        QVERIFY(title && buttons);
        QTRY_COMPARE(current().collection->excluded.size(), 2);
        QTRY_VERIFY(!service.saving_catalog());
        title->setText("Stale name");
        QSignalSpy writes(&service, &DesktopService::catalog_write_finished);
        buttons->button(QDialogButtonBox::Save)->click();
        QTRY_COMPARE(writes.size(), 1);
        QVERIFY(!writes.last().first().toBool());
        QVERIFY(dialog && dialog->isEnabled() && dialog->isVisible());
        dialog->reject();
        QTRY_VERIFY(!dialog);
        service.remove_collection(before);
        QTRY_COMPARE(writes.size(), 2);
        QVERIFY(!writes.last().first().toBool());
        profile.open();
        QTRY_VERIFY(profile.service->is_ready());
        QCOMPARE(profile.service->catalog().filters.size(), 1);
        const auto saved = profile.service->catalog().filters.first();
        QCOMPARE(saved.name, before.name);
        QVERIFY(saved.collection && !saved.collection->paused);
        QCOMPARE(saved.collection->excluded, (QSet<QString>{normalized_path(first), normalized_path(second)}));
    }

    void editing_an_open_filter_keeps_the_live_rule_and_current_permissions() {
        fixture profile;
        const auto folder = profile.root + "/incoming";
        const auto outside = profile.root + "/outside";
        QVERIFY(QDir().mkpath(folder));
        QVERIFY(QDir().mkpath(outside));
        const auto included = folder + "/order-452.txt";
        const auto excluded = folder + "/order-452-secret.txt";
        const auto changed = folder + "/order-453.txt";
        const auto other = outside + "/order-452.txt";
        for (const auto &path : {included, excluded, changed, other})
            QVERIFY(write_file(path, "order"));
        profile.open();
        auto &service = *profile.service;
        QTRY_VERIFY(service.is_ready() && service.files->is_enabled());
        file_collection rule;
        rule.target = file_search_target::names;
        rule.folder = normalized_path(folder);
        rule.excluded.insert(normalized_path(excluded));
        service.save_filter({0, "Orders", "452", "library", {}, 0, Qt::AscendingOrder, rule});
        QTRY_COMPARE(service.catalog().filters.size(), 1);
        const auto before = service.catalog().filters.first();
        service.apply_filter(before);
        auto *title = profile.window->findChild<QLabel *>("active_collection");
        auto *results = profile.window->findChild<SearchResults *>("file_list");
        QVERIFY(title && results);
        QTRY_COMPARE(results->result_count(), 1);
        QCOMPARE(normalized_path(service.selected_file()), normalized_path(included));

        // The existing saved-filter API can update a smart folder without knowing its local paths.
        QWidget owner;
        PluginCatalog catalog(service, &owner);
        const auto active = std::make_shared<std::atomic_bool>(true);
        QJsonObject reply;
        const QJsonObject patch{{"name", "New orders"}, {"query", "453"}};
        catalog.call("catalog.savedFilters.proposeUpdate", {{"target", QString::number(before.id)}, {"patch", patch}},
                     {"catalog.savedFilters.read", "catalog.savedFilters.readSensitive", "catalog.savedFilters.edit"},
                     active, [&](const QJsonObject &value) { reply = value; });
        QTRY_VERIFY(owner.findChild<QDialogButtonBox *>());
        owner.findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
        QTRY_COMPARE(reply.value("result").toObject().value("status").toString(), "applied");
        QCOMPARE(service.active_collection(), before.id);
        QCOMPARE(service.filter.text(), "453");
        QCOMPARE(title->text(), "New orders");
        QCOMPARE(service.collection_options(), rule);
        QTRY_COMPARE(normalized_path(service.selected_file()), normalized_path(changed));
        QCOMPARE(results->result_count(), 1);
        service.apply_filter(before);
        QCOMPARE(service.filter.text(), "453");

        auto current = service.catalog().filters.first();
        current.query = "452";
        current.collection->target = file_search_target::everywhere;
        service.save_filter(current);
        QTRY_COMPARE(service.file_target(), file_search_target::everywhere);
        QTRY_COMPARE(normalized_path(service.selected_file()), normalized_path(included));
        QCOMPARE(results->result_count(), 1);
        service.files->configure(file_search_mode::selected, {outside});
        QTRY_VERIFY(!service.files->indexing_names() && !results->result_count());
        QVERIFY(service.selected_file().isEmpty());
        QCOMPARE(service.active_collection(), before.id);
        service.files->configure(file_search_mode::selected, {profile.root}, {folder});
        QTRY_VERIFY(!service.files->indexing_names() && !results->result_count());
        service.files->configure(file_search_mode::selected, {profile.root});
        QTRY_COMPARE(normalized_path(service.selected_file()), normalized_path(included));
        QCOMPARE(results->result_count(), 1);
        service.set_collection_paused(before.id, true);
        QTRY_COMPARE(service.section(), "organizer");
        QCOMPARE(service.active_collection(), 0);
        QVERIFY(service.filter.text().isEmpty() && service.selected_file().isEmpty());
        service.set_collection_paused(before.id, false);
        QTRY_VERIFY(!service.catalog().filters.first().collection->paused);
        service.apply_filter(current);
        QTRY_COMPARE(normalized_path(service.selected_file()), normalized_path(included));
        service.remove_collection(current);
        QTRY_VERIFY(service.catalog().filters.isEmpty());
        QCOMPARE(service.active_collection(), 0);
        QCOMPARE(service.section(), "organizer");
        QVERIFY(service.filter.text().isEmpty() && service.selected_file().isEmpty());
    }

    void albums_without_a_model_and_saved_sidebar_conditions() {
        fixture profile;
        const auto included = profile.root + "/airplane-452.png";
        const auto excluded = profile.root + "/airplane-452.jpg";
        const auto other = profile.root + "/airplane-452.txt";
        for (const auto &path : {included, excluded, other})
            QVERIFY(write_file(path, "test"));
        profile.open();
        auto &service = *profile.service;
        auto *window = profile.window.get();
        QTRY_VERIFY(service.is_ready() && service.files->is_enabled());
        QVERIFY(!service.files->content_available());
        service.files->update_metadata(included, {"flight", "work"}, true);
        service.files->update_metadata(excluded, {"flight"}, true);
        service.files->update_metadata(other, {"flight", "work"}, false);
        service.navigate("organizer");
        auto *album = window->findChild<QPushButton *>("new_album");
        QVERIFY(album);
        album->click();
        QPointer<QDialog> dialog = window->findChild<QDialog *>("collection_editor");
        QVERIFY(dialog);
        auto *phrase = dialog->findChild<QLineEdit *>("collection_query");
        auto *source = dialog->findChild<QComboBox *>("collection_source");
        auto *status = dialog->findChild<QLabel *>("collection_model_status");
        auto *count = dialog->findChild<QLabel *>("collection_preview_status");
        auto *preview = dialog->findChild<QTreeWidget *>("collection_preview");
        auto *title = dialog->findChild<QLineEdit *>("collection_name");
        auto *buttons = dialog->findChild<QDialogButtonBox *>();
        QVERIFY(phrase && source && status && count && preview && title && buttons);
        QCOMPARE(source->currentData().toString(), "everywhere");
        title->setText("Planes");
        phrase->setText("airplane #flight");
        QTRY_COMPARE(preview->topLevelItemCount(), 2);
        const auto fallback = status->text();
        source->setCurrentIndex(source->findData("photos"));
        const auto checking = count->text();
        QTRY_VERIFY(count->text() != checking);
        QCOMPARE(source->currentData().toString(), "photos");
        QVERIFY(status->isVisible() && status->text() != fallback);
        QCOMPARE(preview->topLevelItemCount(), 0);
        source->setCurrentIndex(source->findData("everywhere"));
        QTRY_COMPARE(preview->topLevelItemCount(), 2);
        QCOMPARE(status->text(), fallback);
        for (int row = 0; row < preview->topLevelItemCount(); ++row) {
            auto *item = preview->topLevelItem(row);
            if (item->data(0, Qt::UserRole).toString() == normalized_path(excluded))
                item->setCheckState(0, Qt::Unchecked);
        }
        buttons->button(QDialogButtonBox::Save)->click();
        QTRY_VERIFY(!dialog);
        QCOMPARE(service.catalog().filters.size(), 1);
        const auto planes = service.catalog().filters.first();
        QVERIFY(planes.collection && planes.collection->pictures);
        QVERIFY(planes.collection->excluded.contains(normalized_path(excluded)));
        QTRY_COMPARE(normalized_path(service.selected_file()), normalized_path(included));

        service.clear_filters();
        service.set_file_target(file_search_target::names);
        service.navigate_tags("favorites", {"work", "flight"});
        auto *input = window->findChild<QLineEdit *>("search_input");
        auto *save = window->findChild<QPushButton *>("save_search");
        auto *results = window->findChild<SearchResults *>("file_list");
        QVERIFY(input && save && results);
        input->setText("452");
        save->click();
        dialog = window->findChild<QDialog *>("collection_editor");
        QVERIFY(dialog);
        source = dialog->findChild<QComboBox *>("collection_source");
        preview = dialog->findChild<QTreeWidget *>("collection_preview");
        buttons = dialog->findChild<QDialogButtonBox *>();
        QVERIFY(source && preview && buttons);
        QCOMPARE(source->currentData().toString(), "names");
        QTRY_COMPARE(preview->topLevelItemCount(), 1);
        QCOMPARE(preview->topLevelItem(0)->data(0, Qt::UserRole).toString(), normalized_path(included));
        buttons->button(QDialogButtonBox::Save)->click();
        QTRY_VERIFY(!dialog);
        QCOMPARE(service.catalog().filters.size(), 2);
        const auto &rules = service.catalog().filters;
        const auto saved = rules.first().id == planes.id ? rules.last() : rules.first();
        QCOMPARE(saved.query, "452 #flight #work");
        QCOMPARE(saved.section, "favorites");
        QVERIFY(saved.collection && saved.collection->target == file_search_target::names);
        QTRY_COMPARE(normalized_path(service.selected_file()), normalized_path(included));
        QCOMPARE(results->result_count(), 1);

        profile.open();
        QTRY_VERIFY(profile.service->is_ready());
        QCOMPARE(profile.service->catalog().filters.size(), 2);
        profile.service->apply_filter(planes);
        QTRY_COMPARE(normalized_path(profile.service->selected_file()), normalized_path(included));
        QCOMPARE(profile.service->collection_options(), *planes.collection);
        profile.service->apply_filter(saved);
        QTRY_COMPARE(normalized_path(profile.service->selected_file()), normalized_path(included));
        QCOMPARE(profile.service->filter.text(), saved.query);
        QCOMPARE(profile.service->section(), "favorites");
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
