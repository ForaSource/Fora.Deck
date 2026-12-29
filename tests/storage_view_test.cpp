#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QSettings>
#include <QTabBar>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QToolButton>
#include <QTranslator>
#include <QTreeWidget>
#include <QtTest>

#include "DesktopService.h"
#include "MainWindow.h"
#include "storage_view.h"
#include "StorageSurvey.h"

namespace {
bool write_file(const QString &path, int size) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly | QIODevice::NewOnly) && file.write(QByteArray(size, 'f')) == size;
}

void capture(QWidget &window, const QString &name) {
    const auto path = qEnvironmentVariable("FORADECK_TEST_CAPTURES");
    if (!path.isEmpty())
        QVERIFY(window.grab().save(QDir(path).filePath(name)));
}
}

class StorageViewTest final : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { qApp->setStyle("Fusion"); }

    void refresh_validates_the_measured_folder_and_drive() {
        QTemporaryDir directory(QDir::current().filePath("storage-refresh-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        const auto profile = directory.filePath("profile");
        QVERIFY(QDir().mkpath(profile));
        QVERIFY(QDir().mkpath(root + "/original"));
        QVERIFY(write_file(root + "/original/setup.msi", 512 * 1024));
        DesktopService service(nullptr, profile, profile + "/library.sqlite");
        QTRY_VERIFY(service.is_ready());
        QMainWindow window;
        window.setCentralWidget(storage_view(service, &window));
        window.resize(1152, 840);
        window.show();
        auto *drives = window.findChild<QComboBox *>("storage_volumes");
        auto *usage = window.findChild<QAbstractButton *>("storage_usage");
        auto *scope = window.findChild<QLineEdit *>("storage_folder");
        auto *start = window.findChild<QPushButton *>("measure_storage");
        auto *refresh = window.findChild<QPushButton *>("storage_refresh");
        auto *cleanup = window.findChild<QPushButton *>("storage_cleanup");
        auto *tabs = window.findChild<QTabWidget *>("storage_results");
        auto *folders = window.findChild<QTreeWidget *>("storage_folders");
        QVERIFY(drives && usage && scope && start && refresh && cleanup && tabs && folders);
        QTRY_VERIFY(drives->count() > 0 && drives->isEnabled());
        scope->setText(root);
        start->click();
        QTRY_VERIFY(tabs->isVisible() && start->isEnabled());
        QVERIFY(cleanup->isVisible() && cleanup->isEnabled());
        QCOMPARE(folders->topLevelItemCount(), 1);
        QVERIFY(folders->topLevelItem(0)->childCount() > 0);
        QCOMPARE(folders->topLevelItem(0)->child(0)->text(0), QString("original"));

        QVERIFY(QDir().rename(root, directory.filePath("moved")));
        QVERIFY(QDir().mkpath(root + "/replacement"));
        QVERIFY(write_file(root + "/replacement/other.msi", 4096));
        refresh->click();
        QTRY_VERIFY(refresh->isEnabled());
        QVERIFY(!tabs->isVisible() && !cleanup->isVisible());
        QCOMPARE(folders->topLevelItemCount(), 0);

        // Simulate a volume connected after the latest drive inventory.
        const auto device = archive::inspect_folder(root).volume;
        const auto index = drives->findData(device);
        QVERIFY(index >= 0);
        drives->setItemData(index, QStringLiteral("previous-device"));
        start->click();
        QTRY_VERIFY(tabs->isVisible() && start->isEnabled());
        QCOMPARE(drives->currentData().toString(), device);
        QVERIFY(usage->isVisible() && !usage->accessibleDescription().isEmpty());
        QVERIFY(cleanup->isVisible() && cleanup->isEnabled());
        QCOMPARE(folders->topLevelItemCount(), 1);
        QVERIFY(folders->topLevelItem(0)->childCount() > 0);
        QCOMPARE(folders->topLevelItem(0)->child(0)->text(0), QString("replacement"));

        const auto moved = directory.filePath("removed");
        QVERIFY(QDir().rename(root, moved));
        start->click();
        QTRY_VERIFY(start->isEnabled());
        QVERIFY(!tabs->isVisible() && !cleanup->isVisible());
        QCOMPARE(folders->topLevelItemCount(), 0);
        QVERIFY(QDir().rename(moved, root));
        start->click();
        QTRY_VERIFY(tabs->isVisible() && start->isEnabled());
        QVERIFY(cleanup->isVisible() && cleanup->isEnabled());
#ifndef Q_OS_WIN
        const auto permissions = QFile::permissions(root);
        QVERIFY(QFile::setPermissions(root, QFile::WriteOwner | QFile::ExeOwner));
        const auto restore = qScopeGuard([&] { QFile::setPermissions(root, permissions); });
        if (!QFileInfo(root).isReadable()) {
            refresh->click();
            QTRY_VERIFY(refresh->isEnabled());
            QVERIFY(!tabs->isVisible() && !cleanup->isVisible());
            QCOMPARE(folders->topLevelItemCount(), 0);
        }
#endif
        // A failed history read must not look like the first visit to an empty profile.
        const auto history = profile + "/storage-history.sqlite";
        QVERIFY(write_file(history, 512));
        auto *clear = window.findChild<QPushButton *>("clear_storage_history");
        QVERIFY(clear);
        const auto summary = storage_survey::latest(service.settings);
        QVERIFY(summary.history_unavailable && !summary.incompatible_history.valid());
        refresh->click();
        QTRY_VERIFY(refresh->isEnabled());
        QVERIFY(!clear->isVisible());
        QCOMPARE(QFileInfo(history).size(), 512);
    }

    void drill_down_beyond_the_first_hundred_folders() {
        QTemporaryDir directory(QDir::current().filePath("storage-branches-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        for (int i = 0; i < 205; ++i)
            QVERIFY(QDir().mkpath(root + '/' + QString::number(i)));
        QVERIFY(QDir().mkpath(root + "/largest/nested/last"));
        QVERIFY(write_file(root + "/largest/nested/last/test.bin", 512 * 1024));
        DesktopService service(nullptr, directory.path(), directory.filePath("library.sqlite"));
        QMainWindow window;
        window.setCentralWidget(storage_view(service, &window));
        window.resize(1152, 840);
        window.show();
        QTRY_VERIFY(service.is_ready());
        auto *scope = window.findChild<QLineEdit *>("storage_folder");
        auto *start = window.findChild<QPushButton *>("measure_storage");
        auto *folders = window.findChild<QTreeWidget *>("storage_folders");
        auto *up = window.findChild<QPushButton *>("storage_up");
        auto *location = window.findChild<QLabel *>("storage_location");
        QVERIFY(scope && start && folders && up && location);
        scope->setText(root);
        QTRY_VERIFY(start->isEnabled());
        start->click();
        QTRY_VERIFY(folders->isVisible());
        auto *top = folders->topLevelItem(0);
        QVERIFY(top && top->childCount() >= 101);
        auto *largest = top->child(0);
        QCOMPARE(largest->text(0), QString("largest"));
        QCOMPARE(top->text(3), QString("100%"));
        QVERIFY(largest->data(3, Qt::UserRole).toDouble() > 0);
        const auto check_page = [top](int visible) {
            int shown = 0;
            qint64 bytes = 0;
            for (int i = 0; i < top->childCount(); ++i) {
                const auto *row = top->child(i);
                if (row->data(0, Qt::UserRole).isValid())
                    ++shown;
                bytes += QLocale{}.toLongLong(row->toolTip(2));
            }
            QCOMPARE(shown, visible);
            QCOMPARE(bytes, QLocale{}.toLongLong(top->toolTip(2)));
        };
        for (int first : {100, 200}) {
            check_page(first);
            auto *more = top->child(first);
            QVERIFY(more && more->text(0).contains("Show more"));
            folders->setCurrentItem(more);
            QTest::keyClick(folders, Qt::Key_Return);
            QVERIFY(top->child(first)->data(0, Qt::UserRole).isValid());
        }
        QVERIFY(top->childCount() >= 206);
        check_page(206);
        QSet<QString> names;
        for (int i = 0; i < 206; ++i)
            names.insert(top->child(i)->text(0));
        QCOMPARE(names.size(), 206);
        QVERIFY(!up->isVisible());
        folders->setCurrentItem(largest);
        QTest::keyClick(folders, Qt::Key_Return);
        QVERIFY(up->isVisible());
        QCOMPARE(folders->rootIndex(), folders->indexFromItem(largest));
        QCOMPARE(folders->currentItem()->text(0), QString("nested"));
        QTest::keyClick(folders, Qt::Key_Return);
        QCOMPARE(folders->currentItem()->text(0), QString("last"));
        QVERIFY(location->text().contains(QDir::toNativeSeparators(root + "/largest/nested")));
        up->click();
        QCOMPARE(folders->rootIndex(), folders->indexFromItem(largest));
        up->click();
        QVERIFY(!up->isVisible());
        QVERIFY(!folders->rootIndex().isValid());
        QCOMPARE(folders->currentItem(), largest);
        QVERIFY(!QFileInfo::exists(directory.filePath("storage-history.sqlite")));
    }

    void storage_is_independent_and_requires_explicit_consent() {
        QTranslator translator;
        if (qEnvironmentVariableIsSet("FORADECK_TEST_TRANSLATION")) {
            QVERIFY(translator.load(qEnvironmentVariable("FORADECK_TEST_TRANSLATION")));
            QVERIFY(qApp->installTranslator(&translator));
        }
        const auto message = [](const char *text) { return QCoreApplication::translate("StorageView", text); };
        const auto has_usage = [&](const QAbstractButton *chart) {
            const auto description = chart->accessibleDescription();
            return description.contains(message("Used"), Qt::CaseInsensitive) &&
                   description.contains(message("Free"), Qt::CaseInsensitive);
        };
        const auto no_earlier =
            message("No earlier measurement for this folder and drive. Earlier changes cannot be reconstructed.");
        QTemporaryDir directory(QDir::current().filePath("storage-view-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("sample");
        QVERIFY(QDir().mkpath(root + "/docs/invoices"));
        QVERIFY(QDir().mkpath(root + "/node_modules"));
        QVERIFY(write_file(root + "/docs/invoices/current.pdf", 65536));
        QVERIFY(write_file(root + "/node_modules/backup.zip", 32768));
        QVERIFY(write_file(root + "/.hidden", 16384));
#ifndef Q_OS_WIN
        QVERIFY(QFile::link(root + "/.hidden", root + "/skip-this-link"));
#endif
        QSettings settings(directory.filePath("settings.ini"), QSettings::IniFormat);
        settings.setValue("onboarding/completed", false);
        settings.setValue("shortcuts/global", "");
        settings.setValue("shortcuts/overlay", "");
        settings.setValue("appearance/animations", false);
        settings.setValue("appearance/theme", qEnvironmentVariable("FORADECK_TEST_THEME", "dark"));
        const int scale = qEnvironmentVariableIntValue("FORADECK_TEST_SCALE");
        settings.setValue("appearance/text_scale", scale > 0 ? scale : 100);
        settings.sync();

        DesktopService service(nullptr, directory.path(), directory.filePath("library.sqlite"));
        MainWindow window(service);
        window.resize(1152, 840);
        window.show();
        QTRY_VERIFY(service.is_ready());
        QVERIFY(!service.files->is_enabled());
        service.navigate("overview");
        QTRY_VERIFY(window.findChild<QAbstractButton *>("storage_volume_card"));
        auto *card = window.findChildren<QAbstractButton *>("storage_volume_card").last();
        const auto selected_drive = card->text();
        QVERIFY(!selected_drive.isEmpty());
        QVERIFY(has_usage(card));
        QTest::keyClick(card, Qt::Key_Return);
        QCOMPARE(service.section(), QString("storage"));
        auto *page = window.findChild<QWidget *>("storage_view");
        QVERIFY(page);
        QTRY_VERIFY(page->isVisible());
        auto *drives = page->findChild<QComboBox *>("storage_volumes");
        auto *usage = page->findChild<QAbstractButton *>("storage_usage");
        auto *scope = page->findChild<QLineEdit *>("storage_folder");
        auto *start = page->findChild<QPushButton *>("measure_storage");
        auto *stop = page->findChild<QPushButton *>("cancel_measurement");
        auto *whole = page->findChild<QPushButton *>("measure_volume");
        auto *save = page->findChild<QCheckBox *>("storage_history_opt_in");
        auto *clear = page->findChild<QPushButton *>("clear_storage_history");
        auto *cleanup = page->findChild<QPushButton *>("storage_cleanup");
        auto *tabs = page->findChild<QTabWidget *>("storage_results");
        auto *folders = page->findChild<QTreeWidget *>("storage_folders");
        auto *types = page->findChild<QTreeWidget *>("storage_types");
        auto *growth = page->findChild<QTreeWidget *>("storage_growth");
        auto *comparison = page->findChild<QLabel *>("storage_comparison");
        auto *status = page->findChild<QLabel *>("storage_status");
        auto *uncertainty = page->findChild<QLabel *>("storage_uncertainty");
        auto *skipped = page->findChild<QPlainTextEdit *>("storage_skipped");
        QVERIFY(drives && usage && scope && start && stop && whole && save && clear && cleanup);
        QVERIFY(tabs && folders && types && growth && comparison && status && uncertainty && skipped);
        QTRY_VERIFY(drives->count() > 0 && drives->isEnabled());
        QCOMPARE(drives->currentText(), selected_drive);
        QVERIFY(usage->isVisible() && usage->isEnabled());
        QCOMPARE(usage->text(), selected_drive);
        QVERIFY(has_usage(usage));
        QTRY_VERIFY(status->y() - save->geometry().bottom() < save->height() + 10);
        capture(window, "storage-initial.png");
        QVERIFY(scope->text().isEmpty() && !start->isEnabled());
        QVERIFY(!save->isChecked() && !clear->isVisible());
        QVERIFY(!tabs->isVisible() && !cleanup->isVisible());
        const auto history_path = directory.filePath("storage-history.sqlite");
        QVERIFY(!QFileInfo::exists(history_path));

        scope->setText(root);
        start->click();
        QTRY_VERIFY(tabs->isVisible() && start->isEnabled());
        QVERIFY(cleanup->isVisible() && cleanup->isEnabled());
        QVERIFY(!QFileInfo::exists(history_path));
        QCOMPARE(folders->topLevelItemCount(), 1);
        auto *top = folders->topLevelItem(0);
        QCOMPARE(top->text(0), QDir::toNativeSeparators(root));
        QCOMPARE(top->text(1), QString("3"));
        QVERIFY(top->childCount() >= 2);
        QCOMPARE(top->child(0)->text(0), QString("docs"));
        top->child(0)->setExpanded(true);
        QVERIFY(top->child(0)->childCount() >= 1);
        QCOMPARE(top->child(0)->child(0)->text(0), QString("invoices"));
        QVERIFY(types->topLevelItemCount() >= 3);
        QCOMPARE(comparison->text(), no_earlier);
#ifndef Q_OS_WIN
        QVERIFY(tabs->isTabVisible(3));
        QVERIFY(skipped->toPlainText().contains("skip-this-link"));
#endif
        capture(window, "storage-folders.png");
        window.resize(820, 765);
        QCoreApplication::processEvents();
        folders->setCurrentItem(top->child(0));
        QTest::keyClick(folders, Qt::Key_Return);
        QCOMPARE(folders->rootIndex(), folders->indexFromItem(top->child(0)));
        QTRY_VERIFY(window.rect().contains(usage->mapTo(&window, usage->rect().topRight())));
        QCoreApplication::processEvents();
        capture(window, "storage-narrow.png");
        window.resize(1152, 840);

        save->setChecked(true);
        start->click();
        QTRY_VERIFY(!save->isChecked() && start->isEnabled());
        QVERIFY(clear->isVisible());
        QCOMPARE(comparison->text(),
                 message("First saved measurement for this folder and drive. Measure again to see changes."));
        const auto baseline = storage_survey::latest(service.settings);
        QVERIFY(baseline.measured.isValid());
        QCOMPARE(baseline.root, root);

        service.settings.setProperty("profile_locked", true);
        emit service.profile_state_changed();
        QVERIFY(!save->isEnabled());
        QVERIFY(!clear->isEnabled());
        QVERIFY(!cleanup->isEnabled());
        service.settings.setProperty("profile_locked", false);
        emit service.profile_state_changed();
        QTRY_VERIFY(start->isEnabled() && clear->isEnabled());

        QVERIFY(write_file(root + "/docs/report.txt", 131072));
        QVERIFY(QFile::rename(root + "/node_modules/backup.zip", root + "/docs/archive.zip"));
        start->click();
        QTRY_VERIFY(start->isEnabled() && growth->topLevelItemCount() == 1);
        tabs->setCurrentIndex(2);
        auto *bar = tabs->tabBar();
        if (tabs->width() > bar->sizeHint().width() + 40) {
            for (auto *button : bar->findChildren<QToolButton *>())
                QVERIFY(!button->isVisible());
        }
        QCOMPARE(growth->topLevelItem(0)->text(0), QDir::toNativeSeparators(root + "/docs"));
        const auto moved = message("Moved or renamed · %1 (%2). Skipped before · %3. Skipped now · %4. "
                                   "Uncertain changes · %5. Other activity can also change free space.");
        QVERIFY(uncertainty->text().startsWith(moved.section("%2", 0, 0).arg(1)));
        QCOMPARE(storage_survey::latest(service.settings).measured, baseline.measured);
        capture(window, "storage-growth.png");

        bool cleared = false;
        QTimer responder;
        responder.setInterval(20);
        connect(&responder, &QTimer::timeout, &window, [&] {
            auto *dialog = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            if (!dialog)
                return;
            cleared = dialog->windowTitle() == message("Clear measurement history?");
            dialog->button(cleared ? QMessageBox::Yes : QMessageBox::Cancel)->click();
        });
        responder.start();
        clear->click();
        responder.stop();
        QVERIFY(cleared);
        QTRY_VERIFY(start->isEnabled() && !clear->isVisible());
        QVERIFY(!storage_survey::latest(service.settings).measured.isValid());
        QCOMPARE(comparison->text(), no_earlier);
        QCOMPARE(growth->topLevelItemCount(), 0);
        QVERIFY(QFileInfo::exists(root + "/docs/archive.zip"));

        // Exercise the guard only. No drive-wide measurement is approved.
        bool asked = false;
        bool started = false;
        bool retained_consent = false;
        responder.disconnect();
        connect(&responder, &QTimer::timeout, &window, [&] {
            if (auto *dialog = qobject_cast<QMessageBox *>(QApplication::activeModalWidget())) {
                asked = dialog->windowTitle() == message("Measure this drive?") &&
                        dialog->defaultButton() == dialog->button(QMessageBox::Cancel);
                retained_consent = save->isChecked();
                dialog->button(QMessageBox::Cancel)->click();
            } else if (stop->isVisible()) {
                started = true;
                stop->click();
            }
        });
        responder.start();
        save->setChecked(true);
        usage->click();
        QTRY_VERIFY(asked || started);
        responder.stop();
        QVERIFY(asked && !started);
        QVERIFY(retained_consent);
        QVERIFY(!tabs->isVisible() && !cleanup->isVisible());

        // A different drive mounted on the same path cannot inherit the selected volume's approval.
        asked = false;
        drives->setItemData(drives->currentIndex(), QStringLiteral("previous-device"));
        responder.start();
        whole->click();
        QTRY_VERIFY(whole->isEnabled());
        responder.stop();
        QVERIFY(!asked && !started);
        QVERIFY(!service.files->is_enabled());
    }
};

QTEST_MAIN(StorageViewTest)
#include "storage_view_test.moc"
