#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QFile>
#include <QHeaderView>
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
#include "storage_tree.h"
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

    void files_share_their_real_folder_and_sort_by_unrounded_values() {
        storage_survey::snapshot view;
        view.root.path = "C:/sample";
        view.compact = true;
        view.entries = {{"notes.txt", 1024, 4096, 10000},
                        {"large.bin", 32768, 8192, 20000},
                        {"alias.bin", 32768, 8192, 20000, false},
                        {"tiny", 4, 4096, 10000}};
        view.folders = {{view.root.path, 16384, 3}, {view.root.path + "/sub", 4096, 1}};
        view.folders[0].logical = 33796;
        view.folders[0].directories = 1;
        view.folders[0].file_count = 3;
        view.folders[1].logical = 4;
        view.folders[1].first_file = 3;
        view.folders[1].file_count = 1;
        StorageTree pane;
        pane.display(view, storage_tree::prepare(view));
        auto *tree = pane.findChild<QTreeView *>("storage_folders");
        auto *metric = pane.findChild<QComboBox *>("storage_metric");
        auto *units = pane.findChild<QComboBox *>("storage_units");
        QVERIFY(tree && metric && units);
        auto *model = tree->model();
        const auto top = model->index(0, 0);
        QCOMPARE(model->columnCount(), 7);
        QCOMPARE(model->rowCount(top), 2);
        const QPersistentModelIndex group = model->index(0, 0, top);
        QCOMPARE(model->rowCount(group), 3);
        QCOMPARE(group.sibling(group.row(), 2).data(Qt::UserRole).toLongLong(), 12288);
        QCOMPARE(group.sibling(group.row(), 5).data(Qt::UserRole).toDouble(), .75);
        tree->expand(group);
        const QPersistentModelIndex file = model->index(0, 0, group);
        QCOMPARE(file.data().toString(), QString("large.bin"));
        QCOMPARE(file.sibling(file.row(), 5).data(Qt::UserRole).toDouble(), .5);
        QCOMPARE(file.sibling(file.row(), 6).data(Qt::UserRole).toLongLong(), 20000);
        QCOMPARE(model->index(2, 2, group).data(Qt::UserRole).toLongLong(), 0);
        tree->setCurrentIndex(file);
        tree->sortByColumn(2, Qt::AscendingOrder);
        QCOMPARE(model->index(0, 0, top).data().toString(), QString("sub"));
        QCOMPARE(file.row(), 2);
        QCOMPARE(tree->currentIndex().data().toString(), QString("large.bin"));
        QVERIFY(tree->isExpanded(group));
        metric->setCurrentIndex(2);
        QCOMPARE(file.sibling(file.row(), 5).data(Qt::UserRole).toDouble(), 1. / 3.);
        units->setCurrentIndex(1);
        QVERIFY(file.sibling(file.row(), 1).data().toString().contains(QLocale{}.toString(32768)));
        pane.display(view, storage_tree::prepare(view));
        QVERIFY(tree->isExpanded(model->index(0, 0, model->index(0, 0))));
        QCOMPARE(tree->currentIndex().data().toString(), QString("large.bin"));
        pane.clear();
        QCOMPARE(model->rowCount(), 0);
    }

    void live_tree_keeps_the_clicked_branch_and_applies_only_the_latest_preview() {
        storage_survey::snapshot view;
        view.root.path = "C:/sample";
        view.compact = true;
        view.folders = {{view.root.path}, {"C:/sample/docs"}, {"C:/sample/docs/notes"}};
        StorageTree pane;
        pane.display(view, storage_tree::prepare(view));
        auto *tree = pane.findChild<QTreeView *>("storage_folders");
        QVERIFY(tree);
        auto *model = tree->model();
        const auto top = model->index(0, 0);
        tree->setCurrentIndex(model->index(0, 0, top));
        QTest::keyClick(tree, Qt::Key_Return);
        QCOMPARE(tree->rootIndex().data().toString(), QString("docs"));
        QSignalSpy resets(model, &QAbstractItemModel::modelReset);
        view.folders.prepend({"C:/sample/other"});
        for (int i = 1; i <= 20; ++i) {
            QTest::keyClick(tree, Qt::Key_Home);
            view.folders.last().allocated = i;
            pane.display(view, storage_tree::prepare(view));
        }
        QCOMPARE(resets.size(), 0);
        QTRY_COMPARE(resets.size(), 1);
        QCOMPARE(tree->rootIndex().data().toString(), QString("docs"));
        QCOMPARE(tree->currentIndex().data().toString(), QString("notes"));
        QCOMPARE(tree->currentIndex().siblingAtColumn(2).data(Qt::UserRole).toLongLong(), 20);
        QTest::keyClick(tree, Qt::Key_Home);
        pane.display(view, storage_tree::prepare(view));
        pane.clear();
        QVERIFY(!tree->rootIndex().isValid());
        QCOMPARE(model->rowCount(), 0);
    }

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
        auto *folders = window.findChild<QTreeView *>("storage_folders");
        QVERIFY(drives && usage && scope && start && refresh && cleanup && tabs && folders);
        QTRY_VERIFY(drives->count() > 0 && drives->isEnabled());
        scope->setText(root);
        start->click();
        QTRY_VERIFY(tabs->isVisible() && start->isEnabled());
        QVERIFY(cleanup->isVisible() && cleanup->isEnabled());
        auto *model = folders->model();
        QCOMPARE(model->rowCount(), 1);
        QCOMPARE(model->index(0, 0, model->index(0, 0)).data().toString(), QString("original"));

        QVERIFY(QDir().rename(root, directory.filePath("moved")));
        QVERIFY(QDir().mkpath(root + "/replacement"));
        QVERIFY(write_file(root + "/replacement/other.msi", 4096));
        refresh->click();
        QTRY_VERIFY(refresh->isEnabled());
        QVERIFY(!tabs->isVisible() && !cleanup->isVisible());
        QCOMPARE(model->rowCount(), 0);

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
        QCOMPARE(model->rowCount(), 1);
        QCOMPARE(model->index(0, 0, model->index(0, 0)).data().toString(), QString("replacement"));

        const auto moved = directory.filePath("removed");
        QVERIFY(QDir().rename(root, moved));
        start->click();
        QTRY_VERIFY(start->isEnabled());
        QVERIFY(!tabs->isVisible() && !cleanup->isVisible());
        QCOMPARE(model->rowCount(), 0);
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
            QCOMPARE(model->rowCount(), 0);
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
        auto *folders = window.findChild<QTreeView *>("storage_folders");
        auto *up = window.findChild<QPushButton *>("storage_up");
        auto *location = window.findChild<QLabel *>("storage_location");
        QVERIFY(scope && start && folders && up && location);
        scope->setText(root);
        QTRY_VERIFY(start->isEnabled());
        start->click();
        QTRY_VERIFY(folders->isVisible() && start->isEnabled());
        auto *model = folders->model();
        const auto top = model->index(0, 0);
        QVERIFY(top.isValid() && model->rowCount(top) >= 206);
        const auto largest = model->index(0, 0, top);
        QCOMPARE(largest.data().toString(), QString("largest"));
        QCOMPARE(top.siblingAtColumn(4).data(Qt::UserRole).toLongLong(), 208);
        QCOMPARE(top.siblingAtColumn(5).data(Qt::UserRole).toDouble(), 1.);
        QVERIFY(largest.siblingAtColumn(5).data(Qt::UserRole).toDouble() > 0);
        QSet<QString> names;
        qint64 bytes = 0;
        for (int i = 0; i < model->rowCount(top); ++i) {
            const auto row = model->index(i, 0, top);
            QCOMPARE(row.parent(), top);
            if (i < 206)
                names.insert(row.data().toString());
            bytes += row.siblingAtColumn(2).data(Qt::UserRole).toLongLong();
        }
        QCOMPARE(names.size(), 206);
        QCOMPARE(bytes, top.siblingAtColumn(2).data(Qt::UserRole).toLongLong());
        QVERIFY(!up->isVisible());
        folders->setCurrentIndex(largest);
        QTest::keyClick(folders, Qt::Key_Return);
        QVERIFY(up->isVisible());
        QCOMPARE(folders->rootIndex(), largest);
        QCOMPARE(folders->currentIndex().data().toString(), QString("nested"));
        QTest::keyClick(folders, Qt::Key_Return);
        QCOMPARE(folders->currentIndex().data().toString(), QString("last"));
        QCOMPARE(location->toolTip(), QDir::toNativeSeparators(root + "/largest/nested").toHtmlEscaped());
        up->click();
        QCOMPARE(folders->rootIndex(), largest);
        up->click();
        QVERIFY(!up->isVisible());
        QVERIFY(!folders->rootIndex().isValid());
        QCOMPARE(folders->currentIndex(), largest);
        QVERIFY(!QFileInfo::exists(directory.filePath("storage-history.sqlite")));
    }

    void opening_a_drive_selects_its_root_and_history_still_requires_consent() {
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
        service.navigate("storage");
        auto *page = window.findChild<QWidget *>("storage_view");
        QVERIFY(page);
        auto *scope = page->findChild<QLineEdit *>("storage_folder");
        auto *drives = page->findChild<QComboBox *>("storage_volumes");
        QVERIFY(scope && drives);
        QTRY_VERIFY(drives->count() > 0 && drives->isEnabled());
        QVERIFY(scope->text().isEmpty());
        service.navigate("overview");
        QTRY_VERIFY(window.findChild<QAbstractButton *>("storage_volume_card"));
        auto *card = window.findChildren<QAbstractButton *>("storage_volume_card").last();
        const auto selected_drive = card->text();
        QVERIFY(!selected_drive.isEmpty());
        QVERIFY(has_usage(card));
        // Stop at the profile guard before the automatic request can inspect a real drive.
        connect(
            scope, &QLineEdit::textChanged, page, [&] { service.settings.setProperty("profile_locked", true); },
            Qt::SingleShotConnection);
        QTest::keyClick(card, Qt::Key_Return);
        QCOMPARE(service.section(), QString("storage"));
        auto *usage = page->findChild<QAbstractButton *>("storage_usage");
        auto *start = page->findChild<QPushButton *>("measure_storage");
        auto *stop = page->findChild<QPushButton *>("cancel_measurement");
        auto *whole = page->findChild<QPushButton *>("measure_volume");
        auto *save = page->findChild<QCheckBox *>("storage_history_opt_in");
        auto *clear = page->findChild<QPushButton *>("clear_storage_history");
        auto *cleanup = page->findChild<QPushButton *>("storage_cleanup");
        auto *toggle = page->findChild<QPushButton *>("storage_toggle_controls");
        auto *tabs = page->findChild<QTabWidget *>("storage_results");
        auto *folders = page->findChild<QTreeView *>("storage_folders");
        auto *types = page->findChild<QTreeWidget *>("storage_types");
        auto *growth = page->findChild<QTreeWidget *>("storage_growth");
        auto *comparison = page->findChild<QLabel *>("storage_comparison");
        auto *status = page->findChild<QLabel *>("storage_status");
        auto *uncertainty = page->findChild<QLabel *>("storage_uncertainty");
        auto *skipped = page->findChild<QPlainTextEdit *>("storage_skipped");
        QVERIFY(drives && usage && scope && start && stop && whole && save && clear && cleanup && toggle);
        QVERIFY(tabs && folders && types && growth && comparison && status && uncertainty && skipped);
        QTRY_VERIFY(page->isVisible());
        QTRY_VERIFY(service.settings.property("profile_locked").toBool());
        QVERIFY(QDir::isAbsolutePath(scope->text()));
        QVERIFY(!stop->isVisible());
        service.settings.setProperty("profile_locked", false);
        emit service.profile_state_changed();
        QTRY_VERIFY(drives->count() > 0 && drives->isEnabled());
        QCOMPARE(drives->currentText(), selected_drive);
        QVERIFY(usage->isVisible() && usage->isEnabled());
        QCOMPARE(usage->text(), selected_drive);
        QVERIFY(has_usage(usage));
        QTRY_VERIFY(status->mapTo(page, QPoint{}).y() - save->mapTo(page, save->rect().bottomLeft()).y() <
                    save->height() + 10);
        capture(window, "storage-initial.png");
        QVERIFY(start->isEnabled());
        QVERIFY(!save->isChecked() && !clear->isVisible());
        QVERIFY(!tabs->isVisible() && !cleanup->isVisible());
        const auto history_path = directory.filePath("storage-history.sqlite");
        QVERIFY(!QFileInfo::exists(history_path));

        scope->setText(root);
        start->click();
        QTRY_VERIFY(tabs->isVisible() && start->isEnabled());
        QVERIFY(cleanup->isVisible() && cleanup->isEnabled());
        QVERIFY(!QFileInfo::exists(history_path));
        const auto *model = folders->model();
        QCOMPARE(model->rowCount(), 1);
        const auto top = model->index(0, 0);
        QCOMPARE(top.data().toString(), QDir::toNativeSeparators(root));
        QCOMPARE(top.siblingAtColumn(3).data().toString(), QString("3"));
        QCOMPARE(top.siblingAtColumn(4).data().toString(), QString("3"));
        QVERIFY(model->rowCount(top) >= 3);
        const auto docs = model->index(0, 0, top);
        QCOMPARE(docs.data().toString(), QString("docs"));
        folders->expand(docs);
        QCOMPARE(model->index(0, 0, docs).data().toString(), QString("invoices"));
        QVERIFY(types->topLevelItemCount() >= 3);
        QCOMPARE(comparison->text(), no_earlier);
#ifndef Q_OS_WIN
        QVERIFY(tabs->isTabVisible(3));
        QVERIFY(skipped->toPlainText().contains("skip-this-link"));
#endif
        capture(window, "storage-folders.png");
        const auto initial_height = folders->height();
        toggle->click();
        QTRY_VERIFY(!usage->isVisible() && !scope->isVisible() && folders->height() > initial_height);
        QVERIFY(model->rowCount(top) >= 3);
        QVERIFY(folders->isExpanded(docs));
        toggle->click();
        QTRY_VERIFY(usage->isVisible() && scope->isVisible());
        window.resize(820, 765);
        QCoreApplication::processEvents();
        folders->setCurrentIndex(docs);
        QTest::keyClick(folders, Qt::Key_Return);
        QCOMPARE(folders->rootIndex(), docs);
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
