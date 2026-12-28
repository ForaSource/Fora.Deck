#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMainWindow>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalSpy>
#include <QTableView>
#include <QTableWidget>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTranslator>

#include "appearance.h"
#include "Archive.h"
#include "archive_view.h"
#include "DesktopService.h"
#include "PluginPresentation.h"

namespace {
bool write_file(const QString &path, const QByteArray &bytes) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}
void capture(QWidget *widget, const QString &name) {
    const auto directory = qEnvironmentVariable("FORADECK_TEST_CAPTURES");
    if (!directory.isEmpty())
        QVERIFY(widget->grab().save(QDir(directory).filePath("archive-" + name + ".png")));
}
bool choose_task(QWidget *page, const QString &task) {
    auto *choice = page->findChild<QPushButton *>("archive_task_" + task);
    if (!choice || !choice->isVisible() || !choice->isEnabled())
        return false;
    choice->click();
    return !choice->isVisible();
}
void verify_table_navigation(QTableView *table) {
    QTRY_VERIFY(table->viewport()->height() >= table->rowHeight(0));
    table->setFocus();
    QTRY_VERIFY(table->hasFocus());
    QTest::keyClick(table, Qt::Key_Tab);
    QTRY_VERIFY(!table->hasFocus());
    auto *next = table->window()->focusWidget();
    QVERIFY(next && next->isVisible());
    QTest::keyClick(next, Qt::Key_Backtab);
    QTRY_VERIFY(table->hasFocus());
}
void apply_test_theme(DesktopService &service) {
    service.settings.setValue("appearance/theme", qEnvironmentVariable("FORADECK_TEST_THEME", "dark"));
    const auto scale = qEnvironmentVariableIntValue("FORADECK_TEST_SCALE");
    service.settings.setValue("appearance/text_scale", scale > 0 ? scale : 100);
    service.settings.setValue("appearance/animations", false);
    appearance::apply(service.settings);
}
}

class ArchiveViewTest final : public QObject {
    Q_OBJECT
    QTranslator translator;

private slots:
    void initTestCase() {
        const auto translation = qEnvironmentVariable("FORADECK_TEST_TRANSLATION");
        if (!translation.isEmpty()) {
            QVERIFY(translator.load(translation));
            QVERIFY(QCoreApplication::installTranslator(&translator));
        }
    }

    void task_selection_and_consent() {
        QTemporaryDir directory(QDir::current().filePath("archive-tasks-XXXXXX"));
        QVERIFY(directory.isValid());
        DesktopService service(nullptr, directory.path(), directory.filePath("foradeck.db"));
        QTRY_VERIFY(service.is_ready());
        apply_test_theme(service);
        QMainWindow window;
        auto *page = archive_view(service, &window);
        window.setCentralWidget(page);
        window.resize(980, 720);
        window.show();
        auto *back = page->findChild<QPushButton *>("archive_back");
        auto *preferences = page->findChild<QPushButton *>("archive_preferences");
        auto *source = page->findChild<QComboBox *>("archive_source");
        auto *target = page->findChild<QLineEdit *>("archive_target");
        auto *description = page->findChild<QLineEdit *>("archive_description");
        auto *pictures = page->findChild<QCheckBox *>("archive_pictures_option");
        auto *consent = page->findChild<QCheckBox *>("archive_consent");
        auto *check = page->findChild<QPushButton *>("archive_check");
        auto *copy = page->findChild<QPushButton *>("archive_copy");
        QVERIFY(back && preferences && source && target && description && pictures && consent && check && copy);
        QVERIFY(!source->isVisible() && !check->isVisible() && !back->isVisible());
        QVERIFY(preferences->isVisible() && preferences->isEnabled());
        QVERIFY(consent->property("foradeckPluginProtected").toBool());
        QCoreApplication::processEvents();
        capture(&window, "tasks");
        preferences->click();
        QPointer<QDialog> dialog = page->findChild<QDialog *>("archive_folders");
        QVERIFY(dialog && dialog->isVisible());
        for (const auto &name : {QStringLiteral("archive_important"), QStringLiteral("archive_exclusions")}) {
            auto *list = dialog->findChild<QListWidget *>(name);
            auto *empty = dialog->findChild<QLabel *>(name + "_empty");
            QVERIFY(list && !list->isVisible() && empty && empty->isVisible() && !empty->text().isEmpty());
        }
        capture(dialog, "folders-empty");
        dialog->reject();
        QTRY_VERIFY(!dialog);
        // The offscreen platform does not reactivate the parent after a modal dialog closes.
        window.activateWindow();
        QTRY_VERIFY(window.isActiveWindow());
        const QStringList tasks{"compare", "duplicates", "backup", "verify", "restore", "resume"};
        for (const auto &name : {"originals", "copies", "other", "changed"})
            QVERIFY(QDir(directory.path()).mkdir(name));
        for (const auto &task : tasks) {
            auto *choice = page->findChild<QPushButton *>("archive_task_" + task);
            QVERIFY2(choice && choice->isVisible() && choice->isEnabled(), qPrintable(task));
            QVERIFY(!choice->text().isEmpty() || !choice->accessibleName().isEmpty());
            choice->setFocus();
            QTRY_VERIFY(choice->hasFocus());
            QTest::keyClick(choice, Qt::Key_Space);
            QVERIFY(!choice->isVisible() && back->isVisible());
            QVERIFY(source->isVisible() && !source->accessibleName().isEmpty());
            const bool needs_target = task != "duplicates" && task != "verify";
            QCOMPARE(target->isVisible(), needs_target);
            QCOMPARE(description->isVisible(), task == "backup");
            QCOMPARE(pictures->isVisible(), task == "compare");
            QVERIFY(!consent->isChecked() && !check->isEnabled() && !copy->isVisible());
            QCoreApplication::processEvents();
            capture(&window, "setup-" + task);
            source->setEditText(directory.filePath("originals"));
            if (needs_target)
                target->setText(directory.filePath("copies"));
            QVERIFY(!check->isEnabled());
            consent->click();
            QVERIFY(check->isEnabled());
            if (task == "compare") {
                pictures->click();
                QVERIFY(!consent->isChecked() && !check->isEnabled());
                consent->click();
                target->setText(directory.filePath("other"));
                QVERIFY(!consent->isChecked() && !check->isEnabled());
                consent->click();
            }
            source->setEditText(directory.filePath("changed"));
            QVERIFY(!consent->isChecked() && !check->isEnabled());
            consent->click();
            QVERIFY(check->isEnabled());
            back->click();
            QVERIFY(choice->isVisible() && !check->isVisible() && !consent->isChecked());
        }
        QVERIFY(archive::cleanup_exclusions(service.settings).isEmpty());
    }

    void remember_requires_an_explicit_save() {
        QTemporaryDir directory(QDir::current().filePath("archive-remember-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto source = directory.filePath("originals");
        const auto target = directory.filePath("copies");
        QVERIFY(QDir().mkdir(source));
        QVERIFY(QDir().mkdir(target));
        QVERIFY(write_file(source + "/one", "one"));
        DesktopService service(nullptr, directory.path(), directory.filePath("foradeck.db"));
        QTRY_VERIFY(service.is_ready());
        apply_test_theme(service);
        QMainWindow window;
        auto *page = archive_view(service, &window);
        window.setCentralWidget(page);
        window.resize(980, 720);
        window.show();
        QVERIFY(choose_task(page, "compare"));
        auto *remember = page->findChild<QPushButton *>("archive_remember");
        auto *source_field = page->findChild<QComboBox *>("archive_source");
        auto *target_field = page->findChild<QLineEdit *>("archive_target");
        auto *consent = page->findChild<QCheckBox *>("archive_consent");
        auto *check = page->findChild<QPushButton *>("archive_check");
        auto *table = page->findChild<QTableView *>("archive_results");
        auto *copy = page->findChild<QPushButton *>("archive_copy");
        QVERIFY(remember && source_field && target_field && consent && check && table && copy);
        source_field->setEditText(source);
        target_field->setText(target);
        QVERIFY(!remember->isVisible());
        consent->click();
        check->click();
        QTRY_VERIFY(remember->isVisible() && remember->isEnabled());
        auto *options = page->findChild<QPushButton *>("archive_options");
        QVERIFY(options && options->isVisible() && !source_field->isVisible());
        options->click();
        QVERIFY(source_field->isVisible() && target_field->isVisible() && consent->isChecked());
        options->click();
        QVERIFY(!source_field->isVisible() && table->isVisible());
        QCOMPARE(table->model()->rowCount(), 1);
        QVERIFY(table->model()->setData(table->model()->index(0, 0), Qt::Unchecked, Qt::CheckStateRole));
        for (const auto decision : {QDialogButtonBox::Cancel, QDialogButtonBox::Save}) {
            remember->click();
            QPointer<QDialog> dialog = page->findChild<QDialog *>("archive_folders");
            QVERIFY(dialog && dialog->isVisible());
            auto *folders = dialog->findChild<QListWidget *>("archive_important");
            auto *reference = dialog->findChild<QLineEdit *>("archive_reference");
            auto *buttons = dialog->findChild<QDialogButtonBox *>();
            QVERIFY(folders && reference && buttons && buttons->button(decision));
            QCOMPARE(folders->count(), 1);
            QCOMPARE(QDir::fromNativeSeparators(folders->item(0)->text()), source);
            QCOMPARE(QDir::fromNativeSeparators(reference->text()), target);
            QVERIFY(archive::cleanup_exclusions(service.settings).isEmpty());
            QVERIFY(!archive::last_check(service.settings, source).checked.isValid());
            if (decision == QDialogButtonBox::Save)
                capture(dialog, "remember");
            else {
                QVERIFY(QDir().rename(target, target + "-offline"));
                buttons->button(QDialogButtonBox::Save)->click();
                QVERIFY(dialog && dialog->isVisible());
                QVERIFY(archive::cleanup_exclusions(service.settings).isEmpty());
                QVERIFY(QDir().rename(target + "-offline", target));
            }
            buttons->button(decision)->click();
            QTRY_VERIFY(!dialog);
            QVERIFY(table->isVisible());
            QCOMPARE(table->model()->rowCount(), 1);
            QCOMPARE(table->model()->index(0, 0).data(Qt::CheckStateRole).toInt(), int(Qt::Unchecked));
            QVERIFY(!copy->isEnabled());
            QVERIFY(QDir(target).isEmpty());
        }
        QCOMPARE(archive::important_folders(service.settings), QStringList{source});
        QCOMPARE(archive::reference_folder(service.settings), target);
        const auto saved = archive::last_check(service.settings, source);
        QVERIFY(saved.checked.isValid());
        QVERIFY(!saved.records.isEmpty());
        QVERIFY(!remember->isVisible());
    }

    void explicit_check_and_confirmed_transfer() {
        QTemporaryDir directory(QDir::current().filePath("archive-view-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto source = directory.filePath("originals");
        const auto target = directory.filePath("collection");
        QVERIFY(QDir().mkdir(source));
        QVERIFY(QDir().mkdir(target));
        QVERIFY(write_file(source + "/one", "one"));
        QVERIFY(write_file(source + "/two", "two"));
        QVERIFY(write_file(target + "/different", "one"));
        DesktopService service(nullptr, directory.path(), directory.filePath("foradeck.db"));
        QTRY_VERIFY(service.is_ready());
        apply_test_theme(service);
        archive::save_folders(service.settings, {source}, archive::inspect_folder(target), {});
        QMainWindow window;
        auto *page = archive_view(service, &window);
        window.setCentralWidget(page);
        window.resize(980, 720);
        window.show();
        QVERIFY(choose_task(page, "compare"));
        auto *consent = page->findChild<QCheckBox *>("archive_consent");
        auto *check = page->findChild<QPushButton *>("archive_check");
        auto *copy = page->findChild<QPushButton *>("archive_copy");
        auto *table = page->findChild<QTableView *>("archive_results");
        auto *target_field = page->findChild<QLineEdit *>("archive_target");
        auto *source_field = page->findChild<QComboBox *>("archive_source");
        auto *filter = page->findChild<QComboBox *>("archive_filter");
        auto *summary = page->findChild<QLabel *>("archive_summary");
        QVERIFY(consent && check && copy && table && target_field && source_field && filter && summary);
        QCOMPARE(QDir::fromNativeSeparators(source_field->currentText()), source);
        QCOMPARE(QDir::fromNativeSeparators(target_field->text()), target);
        QVERIFY(!check->isEnabled());
        QVERIFY(!copy->isVisible());
        QCOMPARE(table->model()->rowCount(), 0);
        consent->click();
        QVERIFY(check->isEnabled());
        check->click();
        QTRY_COMPARE(table->model()->rowCount(), 2);
        QCOMPARE(table->model()->index(0, 0).data(Qt::UserRole).toInt(), int(archive::status::exact));
        capture(&window, "comparison");
        QVERIFY(copy->isVisible() && copy->isEnabled());
        filter->setCurrentIndex(filter->findData(int(archive::status::missing)));
        QCOMPARE(table->model()->rowCount(), 1);
        const auto row = table->model()->index(0, 0);
        QCOMPARE(row.data(Qt::CheckStateRole).toInt(), int(Qt::Checked));
        QVERIFY(table->model()->setData(row, Qt::Unchecked, Qt::CheckStateRole));
        QVERIFY(!copy->isEnabled());
        table->setCurrentIndex(row);
        table->setFocus();
        QTest::keyClick(table, Qt::Key_Space);
        QVERIFY(copy->isEnabled());
        verify_table_navigation(table);
        copy->click();
        QPointer<QDialog> confirmation(page->findChild<QDialog *>("confirm_archive_copy"));
        QVERIFY(confirmation && confirmation->isVisible());
        QVERIFY(confirmation->property("foradeckPluginProtected").toBool());
        auto *paths = confirmation->findChild<QPlainTextEdit *>("archive_confirmation_paths");
        QVERIFY(paths);
        QVERIFY(QDir::fromNativeSeparators(paths->toPlainText()).contains(source + "/two"));
        QVERIFY(QDir::fromNativeSeparators(paths->toPlainText()).contains(target + "/two"));
        capture(confirmation, "confirmation");
        confirmation->reject();
        QTRY_VERIFY(!confirmation);
        QVERIFY(!QFileInfo::exists(target + "/two"));
        copy->click();
        confirmation = page->findChild<QDialog *>("confirm_archive_copy");
        QVERIFY(confirmation && confirmation->isVisible());
        auto *buttons = confirmation->findChild<QDialogButtonBox *>();
        QVERIFY(buttons);
        buttons->accepted();
        QTRY_VERIFY(check->isEnabled());
        QVERIFY(archive::same_content(source + "/two", target + "/two"));
        QVERIFY(!QFileInfo::exists(target + "/one"));
        QVERIFY(!copy->isVisible());
        QCOMPARE(table->model()->rowCount(), 2);
        QCOMPARE(table->model()->index(1, 0).data(Qt::UserRole).toInt(), int(archive::status::copied));
        QVERIFY(QDir().rename(target, target + "-away"));
        QTRY_VERIFY_WITH_TIMEOUT(table->model()->rowCount() == 0, 7000);
        QCOMPARE(summary->text(),
                 QCoreApplication::translate("Fora.Deck", "Not checked. Reconnect the drive and check again."));
        QVERIFY(!consent->isChecked());
        QVERIFY(QDir().mkdir(target));
        consent->click();
        check->click();
        QTRY_VERIFY(check->isEnabled());
        QCOMPARE(table->model()->rowCount(), 0);
        QVERIFY(!copy->isVisible());
        QVERIFY(!QFileInfo::exists(target + "/one"));
        auto *back = page->findChild<QPushButton *>("archive_back");
        QVERIFY(back && back->isVisible() && back->isEnabled());
        back->click();
        QVERIFY(choose_task(page, "duplicates"));
        QCOMPARE(QDir::fromNativeSeparators(source_field->currentText()), source);
        QVERIFY(!consent->isChecked());
        QVERIFY(!target_field->isVisible());
        QVERIFY(!check->isEnabled());
        QVERIFY(write_file(source + "/one-duplicate", "one"));
        consent->click();
        check->click();
        QTRY_COMPARE(table->model()->rowCount(), 1);
        QVERIFY(!copy->isVisible());
        QVERIFY(!QFileInfo::exists(target + "/one"));
    }

    void transfer_check_and_restore_without_originals() {
        QTemporaryDir directory(QDir::current().filePath("archive-transfer-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto source = directory.filePath("originals");
        const auto target = directory.filePath("transfer");
        const auto output = directory.filePath("restored");
        QVERIFY(QDir().mkpath(source + "/Family"));
        QVERIFY(QDir().mkdir(target));
        QVERIFY(QDir().mkdir(output));
#ifdef Q_OS_WIN
        const auto relative = QStringLiteral("/Family/editor.cmd");
        QVERIFY(write_file(source + relative, "@echo off\r\n"));
#else
        const auto relative = QStringLiteral("/Family/org.example.Editor.desktop");
        QVERIFY(
            write_file(source + relative, "[Desktop Entry]\nType=Application\nName=Editor\nDBusActivatable=true\n"));
#endif
        QVERIFY(write_file(source + "/private", "private"));
        DesktopService service(nullptr, directory.path(), directory.filePath("foradeck.db"));
        QTRY_VERIFY(service.is_ready());
        apply_test_theme(service);
        app_record record;
        record.name = "Editor";
        record.path = source + relative;
        QVERIFY(service.save_application(record));
        QTRY_COMPARE(service.catalog().applications.size(), 1);
        QMainWindow window;
        auto *page = archive_view(service, &window);
        window.setCentralWidget(page);
        window.resize(980, 720);
        window.show();
        QVERIFY(choose_task(page, "backup"));
        auto *back = page->findChild<QPushButton *>("archive_back");
        auto *consent = page->findChild<QCheckBox *>("archive_consent");
        auto *check = page->findChild<QPushButton *>("archive_check");
        auto *copy = page->findChild<QPushButton *>("archive_copy");
        auto *table = page->findChild<QTableView *>("archive_results");
        auto *target_field = page->findChild<QLineEdit *>("archive_target");
        auto *source_field = page->findChild<QComboBox *>("archive_source");
        auto *description = page->findChild<QLineEdit *>("archive_description");
        auto *summary = page->findChild<QLabel *>("archive_summary");
        QVERIFY(back && consent && check && copy && table && target_field && source_field && description && summary);
        source_field->setEditText(source);
        target_field->setText(target);
        QVERIFY(description->isVisible());
        description->setText("Family photos");
        consent->click();
        check->click();
        QTRY_COMPARE(table->model()->rowCount(), 2);
        QVERIFY(table->model()->setData(table->model()->index(1, 0), Qt::Unchecked, Qt::CheckStateRole));
        auto approve = [&] {
            copy->click();
            auto *dialog = page->findChild<QDialog *>("confirm_archive_copy");
            QVERIFY(dialog && dialog->isVisible());
            auto *review = dialog->findChild<QTableView *>();
            QVERIFY(review && review->model()->rowCount() == 1);
            dialog->resize(dialog->minimumSize());
            auto *note = dialog->findChild<QLabel *>("archive_confirmation_note");
            auto *destination = dialog->findChild<QLineEdit *>("archive_confirmation_destination");
            QVERIFY(note && destination && destination->isReadOnly());
            QCOMPARE(note->text().contains("Family photos"), description->text() == "Family photos");
            QVERIFY(destination->text().contains(QDir::toNativeSeparators(target_field->text())));
            verify_table_navigation(review);
            QTRY_VERIFY(note->height() >= note->heightForWidth(note->width()));
            auto *buttons = dialog->findChild<QDialogButtonBox *>();
            QVERIFY(buttons && dialog->rect().contains(buttons->geometry()));
            QVERIFY(buttons->button(QDialogButtonBox::Cancel)->isDefault());
            buttons->accepted();
            QTRY_VERIFY(check->isEnabled());
            QVERIFY(!copy->isVisible());
        };
        approve();
        QVERIFY(archive::same_content(source + relative, target + "/Files" + relative));
        QVERIFY(!QFileInfo::exists(target + "/Files/private"));
        QCOMPARE(table->model()->index(1, 0).data(Qt::UserRole).toInt(), int(archive::status::excluded));
        auto *relocate = page->findChild<QPushButton *>("archive_relocate");
        QVERIFY(relocate && relocate->isVisible());
        relocate->click();
        QPointer<QDialog> recovery(page->findChild<QDialog *>("archive_path_recovery"));
        QVERIFY(recovery && recovery->isVisible());
        QVERIFY(recovery->property("foradeckPluginProtected").toBool());
        auto *changes = recovery->findChild<QTableWidget *>();
        QVERIFY(changes);
        QTRY_COMPARE(changes->rowCount(), 1);
        QCOMPARE(changes->item(0, 0)->checkState(), Qt::Unchecked);
        QCOMPARE(QDir::fromNativeSeparators(changes->item(0, 2)->text()), target + "/Files" + relative);
        recovery->reject();
        QTRY_VERIFY(!recovery);
        QCOMPARE(service.catalog().applications.first().path, record.path);
        relocate->click();
        recovery = page->findChild<QDialog *>("archive_path_recovery");
        QVERIFY(recovery);
        changes = recovery->findChild<QTableWidget *>();
        QVERIFY(changes);
        QTRY_COMPARE(changes->rowCount(), 1);
        QVERIFY(changes->item(0, 0)->flags() & Qt::ItemIsUserCheckable);
        changes->item(0, 0)->setCheckState(Qt::Checked);
        recovery->findChild<QDialogButtonBox *>()->accepted();
        QTRY_COMPARE(service.catalog().applications.first().path, target + "/Files" + relative);
        QVERIFY(QFileInfo::exists(record.path));
        // A catalog update can arrive just before the profile operation releases the controls.
        QTRY_VERIFY(!service.profile_busy() && back->isEnabled());
        back->click();
        QVERIFY(choose_task(page, "verify"));
        QCOMPARE(QDir::fromNativeSeparators(source_field->currentText()), target);
        QVERIFY(!description->isVisible());
        QVERIFY(!target_field->isVisible());
        QVERIFY(QDir().rename(source, source + "-offline"));
        QVERIFY(!check->isEnabled());
        QVERIFY(consent->isEnabled());
        consent->click();
        QVERIFY(check->isEnabled());
        check->click();
        QTRY_COMPARE(table->model()->rowCount(), 1);
        QCOMPARE(table->model()->index(0, 0).data(Qt::UserRole).toInt(), int(archive::status::verified));
        QVERIFY(summary->text().contains("Family photos"));
        back->click();
        QVERIFY(choose_task(page, "restore"));
        QCOMPARE(QDir::fromNativeSeparators(source_field->currentText()), target);
        QVERIFY(target_field->isVisible() && target_field->text().isEmpty());
        target_field->setText(output);
        QVERIFY(!consent->isChecked());
        consent->click();
        check->click();
        QTRY_COMPARE(table->model()->rowCount(), 1);
        QCOMPARE(table->model()->index(0, 0).data(Qt::UserRole).toInt(), int(archive::status::planned));
        approve();
        QVERIFY(archive::same_content(output + relative, target + "/Files" + relative));
        QVERIFY(!QFileInfo::exists(output + "/private"));

        back->click();
        QVERIFY(choose_task(page, "backup"));
        QVERIFY(description->text().isEmpty());
        QTemporaryDir next(directory.filePath("another-XXXXXX"));
        QVERIFY(next.isValid());
        source_field->setEditText(output);
        target_field->setText(next.path());
        consent->click();
        check->click();
        QTRY_COMPARE(table->model()->rowCount(), 1);
        approve();
        const auto second = archive::verify_backup(archive::inspect_folder(next.path()));
        QVERIFY(second.ready());
        QVERIFY(second.description.isEmpty());
    }

    void recover_selected_saved_links_without_originals() {
        QTemporaryDir directory(QDir::current().filePath("archive-links-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto source = directory.filePath("Originals");
        const auto target = directory.filePath("Transfer");
        QVERIFY(QDir().mkpath(source + "/Family"));
        QVERIFY(QDir().mkdir(target));
        const auto first = source + "/Family/one.txt";
        const auto second = source + "/Family/two.txt";
        const auto first_copy = target + "/Files/Family/one.txt";
        const auto second_copy = target + "/Files/Family/two.txt";
        QVERIFY(write_file(first, "one"));
        QVERIFY(write_file(second, "two"));
        QVERIFY(write_file(source + "/Family/unsaved.txt", "three"));
        const auto plan = archive::plan_backup(archive::inspect_folder(source), archive::inspect_folder(target));
        QCOMPARE(archive::copy_selected(plan, {0, 1, 2}).count(archive::status::copied), 3);
        DesktopService service(nullptr, directory.path(), directory.filePath("fresh.db"));
        QTRY_VERIFY(service.is_ready());
        apply_test_theme(service);
        service.files->set_saved(first, true);
        service.files->set_saved(second, true);
        service.files->update_metadata(first, {"Family"}, true);
        QTRY_VERIFY(!service.profile_busy());
        QCOMPARE(service.files->saved_path_keys().size(), 2);
        const auto before = service.settings.value("files/saved").toStringList();
        const auto scope = service.files->analysis_scope();
        QVERIFY(QDir().rename(source, source + "-offline"));

        QMainWindow window;
        auto *page = archive_view(service, &window);
        window.setCentralWidget(page);
        window.resize(980, 720);
        window.show();
        QVERIFY(choose_task(page, "verify"));
        auto *consent = page->findChild<QCheckBox *>("archive_consent");
        auto *check = page->findChild<QPushButton *>("archive_check");
        auto *source_field = page->findChild<QComboBox *>("archive_source");
        auto *links = page->findChild<QPushButton *>("archive_relocate_files");
        QVERIFY(consent && check && source_field && links);
        source_field->setEditText(target);
        QVERIFY(!links->isVisible());
        consent->click();
        check->click();
        QTRY_VERIFY(links->isVisible() && links->isEnabled());
        QSignalSpy updates(service.files, &FileManager::saved_paths_changed);
        for (int attempt = 0; attempt < 3; ++attempt) {
            links->click();
            QPointer<QDialog> dialog = page->findChild<QDialog *>("archive_saved_recovery");
            QVERIFY(dialog && dialog->isVisible());
            QVERIFY(dialog->property("foradeckPluginProtected").toBool());
            auto *previous = dialog->findChild<QLineEdit *>("archive_previous_folder");
            auto *table = dialog->findChild<QTableWidget *>();
            auto *buttons = dialog->findChild<QDialogButtonBox *>();
            QVERIFY(previous && table && buttons);
            QVERIFY(previous->text().isEmpty());
            QCOMPARE(table->rowCount(), 0);
            previous->setText(source.left(source.size() - 1));
            QCOMPARE(table->rowCount(), 0);
            previous->setText(QDir::toNativeSeparators(source));
            QCOMPARE(table->rowCount(), 2);
            QCOMPARE(table->item(0, 0)->checkState(), Qt::Unchecked);
            QCOMPARE(table->item(1, 0)->checkState(), Qt::Unchecked);
            QCOMPARE(FileManager::saved_path_identity(table->item(0, 1)->text()),
                     FileManager::saved_path_identity(first_copy));
            QVERIFY(buttons->button(QDialogButtonBox::Cancel)->isDefault());
            table->item(0, 0)->setCheckState(Qt::Checked);
            if (!attempt) {
                verify_table_navigation(table);
                capture(dialog, "saved-links");
                previous->setText("relative");
                QCOMPARE(table->rowCount(), 0);
                buttons->rejected();
            } else {
                if (attempt == 1) {
                    table->item(1, 0)->setCheckState(Qt::Checked);
                    QVERIFY(write_file(second_copy, "changed after preview"));
                }
                buttons->accepted();
            }
            QTRY_VERIFY(!dialog && !service.profile_busy());
            if (attempt < 2) {
                QCOMPARE(updates.count(), 0);
                QCOMPARE(service.settings.value("files/saved").toStringList(), before);
                QCOMPARE(service.files->persisted_saved_paths(), before);
            }
        }
        QCOMPARE(updates.count(), 1);
        const QSet<QString> expected{FileManager::saved_path_identity(first_copy),
                                     FileManager::saved_path_identity(second)};
        QCOMPARE(service.files->saved_path_keys(), expected);
        QSettings stored(service.settings.fileName(), QSettings::IniFormat);
        const auto saved = stored.value("files/saved").toStringList();
        QCOMPARE(QSet<QString>(saved.cbegin(), saved.cend()), expected);
        QVERIFY(service.files->is_favorite(first_copy));
        QCOMPARE(service.files->tags_for(first_copy), QStringList{"Family"});
        QCOMPARE(service.files->analysis_scope().roots, scope.roots);
        QCOMPARE(service.files->analysis_scope().volumes, scope.volumes);
        QVERIFY(!QFileInfo::exists(source));
        auto *options = page->findChild<QPushButton *>("archive_options");
        QVERIFY(options && options->isVisible());
        options->click();
        QVERIFY(consent->isVisible());
        consent->click();
        QVERIFY(!links->isVisible());
    }

    void resume_keeps_skipped_files_in_the_missing_count_data() {
        QTest::addColumn<QString>("entry");
        QTest::newRow("direct") << QStringLiteral("resume");
        QTest::newRow("after-verify") << QStringLiteral("verify");
        QTest::newRow("existing-backup") << QStringLiteral("backup");
    }

    void resume_keeps_skipped_files_in_the_missing_count() {
        QFETCH(QString, entry);
        QTemporaryDir directory(QDir::current().filePath("archive-resume-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto source = directory.filePath("Originals");
        const auto target = directory.filePath("Backup");
        QVERIFY(QDir().mkdir(source));
        QVERIFY(QDir().mkdir(target));
        QVERIFY(write_file(source + "/one", "one"));
        QVERIFY(write_file(source + "/two", "two"));
        const auto backup = archive::inspect_folder(target);
        const auto plan = archive::plan_backup(archive::inspect_folder(source), backup);
        QCOMPARE(archive::copy_selected(plan, {0, 1}).count(archive::status::copied), 2);
        QVERIFY(QFile::rename(target + "/Files/one", directory.filePath("one")));
        QVERIFY(QFile::rename(target + "/Files/two", directory.filePath("two")));

        DesktopService service(nullptr, directory.path(), directory.filePath("fresh.db"));
        QTRY_VERIFY(service.is_ready());
        apply_test_theme(service);
        QMainWindow window;
        auto *page = archive_view(service, &window);
        window.setCentralWidget(page);
        window.resize(980, 720);
        window.show();
        QVERIFY(choose_task(page, entry));
        auto *offer = page->findChild<QPushButton *>("archive_resume_offer");
        auto *consent = page->findChild<QCheckBox *>("archive_consent");
        auto *check = page->findChild<QPushButton *>("archive_check");
        auto *copy = page->findChild<QPushButton *>("archive_copy");
        auto *table = page->findChild<QTableView *>("archive_results");
        auto *summary = page->findChild<QLabel *>("archive_summary");
        auto *target_field = page->findChild<QLineEdit *>("archive_target");
        auto *source_field = page->findChild<QComboBox *>("archive_source");
        QVERIFY(offer && consent && check && copy && table && summary && target_field && source_field);
        const bool verify = entry == "verify";
        source_field->setEditText(verify ? target : source);
        if (!verify)
            target_field->setText(target);
        QVERIFY(!offer->isVisible());
        if (entry != "resume") {
            consent->click();
            check->click();
            QTRY_VERIFY(offer->isVisible() && offer->isEnabled());
            QVERIFY(!copy->isVisible());
            if (verify) {
                QCOMPARE(table->model()->rowCount(), 2);
                QCOMPARE(table->model()->index(0, 0).data(Qt::UserRole).toInt(), int(archive::status::incomplete));
            }
            capture(&window, verify ? "incomplete" : "existing-backup");
            offer->click();
            QVERIFY(!offer->isVisible() && !consent->isChecked() && !check->isEnabled());
            QVERIFY(target_field->isVisible());
            QCOMPARE(QDir::fromNativeSeparators(target_field->text()), target);
            QCOMPARE(table->model()->rowCount(), 0);
            if (verify) {
                QVERIFY(source_field->currentText().isEmpty());
                source_field->setEditText(source);
            } else {
                QCOMPARE(QDir::fromNativeSeparators(source_field->currentText()), source);
            }
        }
        consent->click();
        check->click();
        QTRY_COMPARE(table->model()->rowCount(), 2);
        const auto missing = QCoreApplication::translate("Fora.Deck", " · Missing: %1 · Changed or unreadable: %2");
        QVERIFY2(summary->text().contains(missing.arg(2).arg(0)), qPrintable(summary->text()));
        QVERIFY(table->model()->setData(table->model()->index(1, 0), Qt::Unchecked, Qt::CheckStateRole));
        copy->click();
        auto *dialog = page->findChild<QDialog *>("confirm_archive_copy");
        QVERIFY(dialog && dialog->isVisible());
        auto *buttons = dialog->findChild<QDialogButtonBox *>();
        QVERIFY(buttons);
        buttons->accepted();
        QTRY_VERIFY(check->isEnabled());
        QVERIFY2(summary->text().contains(missing.arg(1).arg(0)), qPrintable(summary->text()));
        QCOMPARE(table->model()->index(1, 0).data(Qt::UserRole).toInt(), int(archive::status::incomplete));
        QCOMPARE(archive::verify_backup(backup).count(archive::status::incomplete), 1);
        auto *recheck = page->findChild<QPushButton *>("archive_recheck");
        QVERIFY(recheck && recheck->isVisible() && recheck->isEnabled());
        recheck->click();
        QTRY_VERIFY(check->isEnabled());
        QCOMPARE(table->model()->index(1, 0).data(Qt::CheckStateRole).toInt(), int(Qt::Checked));
    }

    void album_with_two_new_branches_for_one_year_requires_manual_selection() {
        QTemporaryDir directory(QDir::current().filePath("archive-branches-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto source = directory.filePath("Family");
        const auto target = directory.filePath("Archive");
        const auto album = target + "/Family";
        QVERIFY(QDir().mkpath(album));
        QImage photo(32, 24, QImage::Format_RGB32);
        photo.fill(Qt::green);
        for (const auto *branch : {"/Dad/1994", "/Mom/1994", "/Mom/1998/Beach", "/Mom/1998/Trip"}) {
            QVERIFY(QDir().mkpath(source + branch));
            QVERIFY(photo.save(source + branch + "/one.png"));
        }
        DesktopService service(nullptr, directory.path(), directory.filePath("foradeck.db"));
        QTRY_VERIFY(service.is_ready());
        apply_test_theme(service);
        archive::save_folders(service.settings, {source}, archive::inspect_folder(target), {});
        QMainWindow window;
        auto *page = archive_view(service, &window);
        window.setCentralWidget(page);
        window.resize(980, 720);
        window.show();
        QVERIFY(choose_task(page, "compare"));
        auto *consent = page->findChild<QCheckBox *>("archive_consent");
        auto *check = page->findChild<QPushButton *>("archive_check");
        auto *copy = page->findChild<QPushButton *>("archive_copy");
        auto *find = page->findChild<QPushButton *>("archive_find_albums");
        auto *table = page->findChild<QTableView *>("archive_results");
        QVERIFY(consent && check && copy && find && table);
        consent->click();
        check->click();
        QTRY_VERIFY(find->isVisible());
        QCOMPARE(table->model()->rowCount(), 4);
        for (int row = 0; row < 4; ++row)
            QCOMPARE(table->model()->index(row, 0).data(Qt::CheckStateRole).toInt(), int(Qt::Checked));
        find->click();
        QPointer<QDialog> dialog(page->findChild<QDialog *>("archive_photo_albums"));
        QVERIFY(dialog);
        auto *options = dialog->findChild<QTableWidget *>("album_options");
        auto *apply = dialog->findChild<QPushButton *>("album_apply");
        QVERIFY(options && apply);
        QTRY_COMPARE(options->rowCount(), 1);
        options->selectRow(0);
        apply->click();
        QTRY_VERIFY(!dialog);
        QVERIFY(!consent->isChecked());
        consent->click();
        check->click();
        QTRY_COMPARE(table->model()->rowCount(), 4);
        for (int row = 0; row < 4; ++row) {
            const auto path = QDir::fromNativeSeparators(table->model()->index(row, 1).data().toString());
            const auto index = table->model()->index(row, 0);
            QVERIFY(index.flags() & Qt::ItemIsUserCheckable);
            const bool ambiguous = path.contains("/1994/");
            QCOMPARE(index.data(Qt::CheckStateRole).toInt(), int(ambiguous ? Qt::Unchecked : Qt::Checked));
            if (path.startsWith("Dad/"))
                QVERIFY(table->model()->setData(index, Qt::Checked, Qt::CheckStateRole));
        }
        copy->click();
        auto *confirmation = page->findChild<QDialog *>("confirm_archive_copy");
        QVERIFY(confirmation && confirmation->isVisible());
        auto *buttons = confirmation->findChild<QDialogButtonBox *>();
        QVERIFY(buttons);
        buttons->accepted();
        QTRY_VERIFY(check->isEnabled());
        QVERIFY(QFileInfo::exists(album + "/Dad/1994/one.png"));
        QVERIFY(!QFileInfo::exists(album + "/Mom/1994"));
        QVERIFY(QFileInfo::exists(album + "/Mom/1998/Beach/one.png"));
        QVERIFY(QFileInfo::exists(album + "/Mom/1998/Trip/one.png"));
    }

    void choose_existing_album_and_require_a_new_comparison() {
        QTemporaryDir directory(QDir::current().filePath("archive-album-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto source = directory.filePath("Originals");
        const auto target = directory.filePath("Archive");
        const auto originals = source + "/1998";
        const auto album = target + "/Family/1998";
        QVERIFY(QDir().mkpath(originals));
        QVERIFY(QDir().mkpath(album));
        QVERIFY(QDir().mkpath(target + "/Family/2001"));
        QImage picture(32, 24, QImage::Format_RGB32);
        picture.fill(Qt::red);
        QVERIFY(picture.save(originals + "/one.png"));
        QVERIFY(QFile::copy(originals + "/one.png", album + "/reddish.png"));
        picture.fill(Qt::green);
        QVERIFY(picture.save(originals + "/two.png"));
        DesktopService service(nullptr, directory.path(), directory.filePath("foradeck.db"));
        QTRY_VERIFY(service.is_ready());
        apply_test_theme(service);
        archive::save_folders(service.settings, {source}, archive::inspect_folder(target), {});
        QMainWindow window;
        auto *page = archive_view(service, &window);
        window.setCentralWidget(page);
        window.resize(980, 720);
        window.show();
        QVERIFY(choose_task(page, "compare"));
        auto *consent = page->findChild<QCheckBox *>("archive_consent");
        auto *check = page->findChild<QPushButton *>("archive_check");
        auto *copy = page->findChild<QPushButton *>("archive_copy");
        auto *find = page->findChild<QPushButton *>("archive_find_albums");
        auto *target_field = page->findChild<QLineEdit *>("archive_target");
        auto *source_field = page->findChild<QComboBox *>("archive_source");
        auto *table = page->findChild<QTableView *>("archive_results");
        QVERIFY(consent && check && copy && find && target_field && source_field && table);
        QVERIFY(!find->isVisible());
        consent->click();
        check->click();
        QTRY_VERIFY(find->isVisible());
        find->click();
        QPointer<QDialog> dialog(page->findChild<QDialog *>("archive_photo_albums"));
        QVERIFY(dialog && dialog->isVisible());
        auto *options = dialog->findChild<QTableWidget *>("album_options");
        auto *dates = dialog->findChild<QTableWidget *>("album_dates");
        auto *year = dialog->findChild<QComboBox *>("album_year");
        auto *ocr = dialog->findChild<QPushButton *>("album_ocr");
        auto *apply = dialog->findChild<QPushButton *>("album_apply");
        auto *details = dialog->findChild<QPlainTextEdit *>("album_details");
        auto *tabs = dialog->findChild<QTabWidget *>();
        QVERIFY(options && dates && year && ocr && apply && details && tabs);
        QTRY_COMPARE(options->rowCount(), 1);
        QCOMPARE(dates->rowCount(), 2);
        QCOMPARE(year->currentData().toInt(), 1998);
        QVERIFY(!ocr->isEnabled());
        dialog->resize(dialog->minimumSize());
        verify_table_navigation(options);
        tabs->setCurrentIndex(1);
        verify_table_navigation(dates);
        QVERIFY(details->toPlainText().contains("1998"));
        QVERIFY(!apply->isEnabled());
        year->setCurrentIndex(year->findData(2001));
        QCOMPARE(QDir::fromNativeSeparators(options->item(0, 0)->text()), QStringLiteral("Family/2001"));
        year->setCurrentIndex(year->findData(1998));
        options->selectRow(0);
        QVERIFY(apply->isEnabled());
        QVERIFY(dialog->rect().contains(apply->mapTo(dialog, apply->rect().center())));
        QVERIFY(QDir::fromNativeSeparators(details->toPlainText()).contains(originals));
        capture(dialog, "albums");
        apply->click();
        QTRY_VERIFY(!dialog);
        QVERIFY(!consent->isChecked() && !check->isEnabled());
        QVERIFY(!copy->isVisible());
        QCOMPARE(QDir::fromNativeSeparators(source_field->currentText()), originals);
        QCOMPARE(QDir::fromNativeSeparators(target_field->text()), album);
        QCOMPARE(archive::reference_folder(service.settings), target);
        QVERIFY(!QFileInfo::exists(album + "/two.png"));
        consent->click();
        check->click();
        QTRY_COMPARE(table->model()->rowCount(), 2);
        QCOMPARE(table->model()->index(1, 0).data(Qt::UserRole).toInt(), int(archive::status::missing));
        QCOMPARE(QDir::fromNativeSeparators(table->model()->index(1, 3).data().toString()), album + "/two.png");
        QVERIFY(QDir().rename(album, album + "-old"));
        QVERIFY(QDir().mkdir(album));
        check->click();
        QTRY_VERIFY(check->isEnabled());
        QCOMPARE(table->model()->rowCount(), 0);
        QVERIFY(!copy->isVisible());
        QVERIFY(QDir(album).isEmpty());
    }

    void failed_reminder_does_not_remove_protections_when_cancelled() {
        QTemporaryDir directory(QDir::current().filePath("archive-protection-XXXXXX"));
        QVERIFY(directory.isValid());
        DesktopService service(nullptr, directory.path(), directory.filePath("foradeck.db"));
        QTRY_VERIFY(service.is_ready());
        const auto important = directory.filePath("important");
        const auto excluded = directory.filePath("excluded");
        // A stored archive can have a stable ID but be temporarily disconnected.
        archive::folder reference{directory.filePath("offline"), {}, QByteArray("archive-folder")};
#ifdef Q_OS_WIN
        reference.volume =
            QString::fromLatin1(QByteArray(R"(\\?\Volume{fad51682-806d-4c64-b62d-af893f3fe22e}\)").toHex());
#else
        reference.volume = "uuid:fad51682-806d-4c64-b62d-af893f3fe22e:";
#endif
        QVERIFY(archive::supports_reminders(reference));
        archive::save_folders(service.settings, {important}, reference, {excluded});
        service.settings.sync();
        const auto before = archive::cleanup_exclusions(service.settings);
        QMainWindow window;
        auto *page = archive_view(service, &window);
        window.setCentralWidget(page);
        window.show();
        auto *preferences = page->findChild<QPushButton *>("archive_preferences");
        QVERIFY(preferences);
        preferences->click();
        QPointer<QDialog> dialog = page->findChild<QDialog *>("archive_folders");
        QVERIFY(dialog);
        auto *folders = dialog->findChild<QListWidget *>("archive_important");
        auto *exclusions = dialog->findChild<QListWidget *>("archive_exclusions");
        auto *reminder = dialog->findChild<QCheckBox *>("archive_reconnect");
        auto *warning = dialog->findChild<QLabel *>("archive_history_warning");
        auto *buttons = dialog->findChild<QDialogButtonBox *>();
        QVERIFY(folders && exclusions && reminder && reminder->isEnabled() && buttons);
        QVERIFY(warning && !warning->isVisible());
        folders->clear();
        QVERIFY(warning->isVisible() && !warning->text().isEmpty());
        exclusions->clear();
        reminder->setChecked(true);
        buttons->button(QDialogButtonBox::Save)->click();
        QVERIFY(dialog && dialog->isVisible());
        buttons->button(QDialogButtonBox::Cancel)->click();
        QTRY_VERIFY(!dialog);
        service.settings.sync();
        QCOMPARE(archive::cleanup_exclusions(service.settings), before);
        QCOMPARE(archive::reference_location(service.settings), reference);
        QVERIFY(!archive::reconnect_reminder(service.settings).enabled());
        QSettings reopened(service.settings.fileName(), QSettings::IniFormat);
        QCOMPARE(archive::cleanup_exclusions(reopened), before);
    }

    void protected_lists_and_visual_theme_data() {
        QTest::addColumn<QString>("theme");
        QTest::newRow("dark") << QStringLiteral("dark");
        QTest::newRow("light") << QStringLiteral("light");
    }

    void protected_lists_and_visual_theme() {
        QFETCH(QString, theme);
        QTemporaryDir directory(QDir::current().filePath("archive-theme-XXXXXX"));
        QVERIFY(directory.isValid());
        DesktopService service(nullptr, directory.path(), directory.filePath("foradeck.db"));
        QTRY_VERIFY(service.is_ready());
        service.settings.setValue("appearance/theme", theme);
        service.settings.setValue("appearance/text_scale", 120);
        appearance::apply(service.settings);
        archive::save_folders(service.settings, {directory.filePath("Долгое название важной папки")}, {},
                              {directory.filePath("drafts")});
        PluginPresentation presentation;
        QMainWindow window;
        auto *page = archive_view(service, &window);
        window.setCentralWidget(page);
        presentation.set_main_window(&window);
        presentation.apply_region("shell", page);
        window.resize(570, 600);
        window.show();
        auto *preferences = page->findChild<QPushButton *>("archive_preferences");
        QVERIFY(preferences && preferences->isVisible());
        auto *scroll = qobject_cast<QScrollArea *>(page);
        QVERIFY(scroll);
        QTRY_COMPARE(scroll->horizontalScrollBar()->maximum(), 0);
        capture(&window, theme + "-small");
        preferences->click();
        auto *dialog = page->findChild<QDialog *>("archive_folders");
        QVERIFY(dialog && dialog->isVisible());
        auto *important = dialog->findChild<QListWidget *>("archive_important");
        auto *excluded = dialog->findChild<QListWidget *>("archive_exclusions");
        QVERIFY(important && excluded);
        QCOMPARE(important->count(), 1);
        QCOMPARE(excluded->count(), 1);
        capture(dialog, theme + "-folders");
        const auto style = dialog->styleSheet();
        const QJsonObject palette{{"background", "#ffc0a0"},
                                  {"surface", "#ffc0a0"},
                                  {"text", "#000000"},
                                  {"accent", "#000000"},
                                  {"accentText", "#ffffff"}};
        const QJsonObject popups{{"palette", palette}};
        const QJsonObject surfaces{{"popups", popups}};
        const QJsonObject values{{"surfaces", surfaces}, {"palette", palette}};
        QVERIFY(presentation.publish("archive-test", "ui.themes.publish", {{"theme", values}}).contains("result"));
        presentation.choose_theme("archive-test");
        QTRY_VERIFY(dialog->styleSheet() != style);
        capture(dialog, theme + "-plugin");
        presentation.remove("archive-test");
        QCOMPARE(dialog->styleSheet(), style);
        excluded->setCurrentRow(0);
        auto *remove = dialog->findChild<QPushButton *>("archive_exclusions_remove");
        auto *empty = dialog->findChild<QLabel *>("archive_exclusions_empty");
        QVERIFY(remove && remove->isVisible() && remove->isEnabled() && empty && !empty->isVisible());
        remove->click();
        QCOMPARE(excluded->count(), 0);
        QVERIFY(!excluded->isVisible() && empty->isVisible() && !remove->isVisible());
        auto *buttons = dialog->findChild<QDialogButtonBox *>();
        QVERIFY(buttons && buttons->button(QDialogButtonBox::Save)->isVisible());
        buttons->button(QDialogButtonBox::Save)->click();
        QCOMPARE(archive::cleanup_exclusions(service.settings), archive::important_folders(service.settings));
    }
};

QTEST_MAIN(ArchiveViewTest)
#include "archive_view_test.moc"
