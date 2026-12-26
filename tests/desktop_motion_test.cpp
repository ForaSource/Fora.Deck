#include <algorithm>
#include <cstring>
#include <QApplication>
#include <QBuffer>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QFile>
#include <QFileDialog>
#include <QFontDatabase>
#include <QGroupBox>
#include <QHash>
#include <QHeaderView>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QMimeDatabase>
#include <QNetworkProxy>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProcess>
#include <QProgressBar>
#include <QPushButton>
#include <QScopeGuard>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QSet>
#include <QSignalSpy>
#include <QSlider>
#include <QSpinBox>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QStandardPaths>
#include <QStyledItemDelegate>
#include <QStyleOptionViewItem>
#include <QTabBar>
#include <QTableWidget>
#include <QTabWidget>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QTextEdit>
#include <QTimer>
#include <QToolButton>
#include <QTranslator>
#include <QTreeWidget>
#include <QtTest>
#include <QUrl>
#include <QUuid>
#include <QVariantAnimation>

#include "appearance.h"
#include "browser_import.h"
#include "browser_session_fixture.h"
#include "BrowserImportProtocol.h"
#include "content_search_fixture.h"
#include "ContentModels.h"
#include "ContentOcr.h"
#include "DesktopService.h"
#include "MainWindow.h"
#include "PathHelpers.h"
#include "PlatformIntegration.h"
#include "PluginPresentation.h"
#include "ProfileBackup.h"
#include "SearchResults.h"
#include "workspace_window_fixture.h"
#include "WorkspacesView.h"

namespace {
void capture_widget(QWidget *widget, const QString &filename) {
    const auto directory = qEnvironmentVariable("FORADECK_TEST_CAPTURES");
    if (!directory.isEmpty())
        QVERIFY(widget->grab().save(QDir(directory).filePath(filename)));
}

#ifdef FORADECK_ENABLE_BROWSER_EXTENSION
QString browser_host_program(QProcess &host) {
    const auto installed = qEnvironmentVariable("FORADECK_TEST_BROWSER_HOST");
    if (installed.isEmpty())
        return FORADECK_BROWSER_HOST;
    host.setWorkingDirectory(QDir::tempPath());
#ifdef Q_OS_WIN
    // Only the test executable needs the SDK. The host must use the installed DLLs.
    auto environment = QProcessEnvironment::systemEnvironment();
    const auto system_root = environment.value("SystemRoot");
    environment.insert("PATH", system_root + "/System32;" + system_root);
    host.setProcessEnvironment(environment);
#endif
    return installed;
}
#endif

class TestDesktop {
    QTemporaryDir profile;

public:
    std::unique_ptr<DesktopService> service;
    std::unique_ptr<MainWindow> window;

    explicit TestDesktop(std::unique_ptr<WorkspaceCoordinator> coordinator = {}) {
        QSettings settings(profile.filePath("settings.ini"), QSettings::IniFormat);
        settings.setValue("onboarding/completed", false);
        settings.setValue("appearance/animations", false);
        settings.setValue("appearance/theme", qEnvironmentVariable("FORADECK_TEST_THEME", "dark"));
        const auto scale = qEnvironmentVariableIntValue("FORADECK_TEST_SCALE");
        settings.setValue("appearance/text_scale", scale > 0 ? scale : 100);
        settings.setValue("shortcuts/global", "");
        settings.setValue("shortcuts/overlay", "");
        settings.setValue("search/overlay_rows", 7);
        settings.sync();
        reopen(std::move(coordinator));
    }

    void reopen(std::unique_ptr<WorkspaceCoordinator> coordinator = {}) {
        window.reset();
        service.reset();
        service = std::make_unique<DesktopService>(nullptr, profile.path(), profile.filePath("library.sqlite"),
                                                   std::move(coordinator));
        window = std::make_unique<MainWindow>(*service);
        window->show();
    }

    void enable_file_search() {
        QStringList exclusions;
        for (const auto location :
             {QStandardPaths::DesktopLocation, QStandardPaths::DocumentsLocation, QStandardPaths::DownloadLocation})
            exclusions.append(QStandardPaths::writableLocation(location));
        service->files->configure(file_search_mode::basic, {}, exclusions);
        service->set_searching_files(true);
    }

    void index_fixture(const QString &source) {
        // Basic mode also walks mounted drives. Keep the fixture on its real volume, without timing the
        // contents of unrelated devices (notably the host driver tree mounted inside WSL).
        const auto path = FileManager::saved_path_identity(source);
        auto exclusions = FileManager::volume_roots();
        exclusions.removeIf([&](const QString &root) {
            return path == root || path.startsWith(root.endsWith('/') ? root : root + '/');
        });
        for (const auto location :
             {QStandardPaths::DesktopLocation, QStandardPaths::DocumentsLocation, QStandardPaths::DownloadLocation})
            exclusions.append(QStandardPaths::writableLocation(location));
        service->files->configure(file_search_mode::basic, {source}, exclusions);
    }

    QString file(const QString &name, const QByteArray &data) {
        QFile fixture(profile.filePath(name));
        if (!fixture.open(QIODevice::WriteOnly) || fixture.write(data) != data.size())
            return {};
        return fixture.fileName();
    }

    void trigger(const QString &name) {
        if (auto *action = window->findChild<QAction *>(name))
            action->trigger();
    }

    QString application_file(const QString &name) {
#ifdef Q_OS_WIN
        return file(name + ".cmd", "@echo off\r\n");
#else
        const auto path = file(name, "#!/bin/sh\nexit 0\n");
        if (!QFile::setPermissions(path, QFile::permissions(path) | QFileDevice::ExeOwner))
            return {};
        return path;
#endif
    }
};

bool drop_urls(QWidget *target, const QList<QUrl> &urls, Qt::DropActions actions = Qt::CopyAction) {
    QMimeData mime;
    mime.setUrls(urls);
    const auto point = target->rect().center();
    QDragEnterEvent enter(point, actions, &mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(target, &enter);
    if (!enter.isAccepted())
        return false;
    QDropEvent drop(point, actions, &mime, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(target, &drop);
    return drop.isAccepted() && drop.dropAction() == Qt::CopyAction;
}

bool choose_file_with_keyboard(QDialog *form, const QString &path) {
    auto *picker = form->findChild<QPushButton *>("drop_file_picker");
    if (!picker)
        return false;
    int attempts = 0;
    bool accepted = false;
    QTimer respond;
    QObject::connect(&respond, &QTimer::timeout, &respond, [&] {
        if (auto *chooser = form->findChild<QFileDialog *>()) {
            if (++attempts > 40) {
                chooser->reject();
                return;
            }
            if (auto *filename = chooser->findChild<QLineEdit *>("fileNameEdit")) {
                filename->setText(path);
                if (chooser->selectedFiles() == QStringList{path}) {
                    static_cast<QDialog *>(chooser)->accept();
                    accepted = chooser->result() == QDialog::Accepted;
                }
            }
        }
    });
    respond.start(50);
    picker->setFocus();
    QTest::keyClick(picker, Qt::Key_Return);
    return accepted;
}
}

class DesktopMotionTest : public QObject {
    Q_OBJECT
signals:
    void link_opened(const QUrl &url);

private slots:
    void initTestCase() {
        qApp->setStyle("Fusion");
        qApp->setApplicationDisplayName("Fora.Deck");
        qApp->setAttribute(Qt::AA_DontUseNativeDialogs);
    }

    void quit_shows_pending_catalog_errors() {
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        QSignalSpy messages(desktop.service.get(), &DesktopService::message);
        desktop.service->save_tag({}, "invalid tag");
        QVERIFY(desktop.service->saving_catalog());
        desktop.trigger("quit");
        QVERIFY(desktop.window->isVisible());
        QTRY_VERIFY(!desktop.service->saving_catalog());
        QVERIFY(!messages.isEmpty());
        QVERIFY(desktop.window->isVisible());
        QVERIFY(desktop.service->catalog().tags.isEmpty());
    }

    void quit_shows_pending_export_errors_data() {
        QTest::addColumn<QString>("operation");
        QTest::newRow("profile-backup") << QString("profile_backup");
        QTest::newRow("catalog-export") << QString("export");
        QTest::newRow("diagnostic-report") << QString("diagnostics");
    }

    void quit_shows_pending_export_errors() {
        QFETCH(QString, operation);
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath("missing/output");
        QSignalSpy operations(&service, &DesktopService::operation_changed);
        QSignalSpy messages(&service, &DesktopService::message);
        if (operation == "profile_backup")
            QVERIFY(service.backup_profile(path));
        else if (operation == "export")
            service.export_catalog(path);
        else
            QVERIFY(service.export_diagnostics(path));

        desktop.trigger("quit");
        QVERIFY(desktop.window->isVisible());
        const auto export_failed = [&] {
            return std::ranges::any_of(operations, [&](const auto &event) {
                const auto result = event.front().template value<operation_result>();
                return result.operation == operation && result.state == operation_state::error;
            });
        };
        QTRY_VERIFY(export_failed());
        QVERIFY(!messages.isEmpty());
        QVERIFY(desktop.window->isVisible());
        QVERIFY(!QFile::exists(path));
    }

    void closing_drains_queued_catalog_edits() {
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        const auto database = profile.filePath("library.sqlite");
        constexpr int count = 32;
        {
            DesktopService service(nullptr, profile.path(), database);
            QTRY_VERIFY(service.is_ready());
            for (int i = 0; i < count; ++i)
                service.save_tag({}, QString("Tag%1").arg(i));
        }
        DesktopService reopened(nullptr, profile.path(), database);
        QTRY_VERIFY(reopened.is_ready());
        QCOMPARE(reopened.catalog().tags.size(), count);
    }

    void tutorial_dismissal_waits_for_profile_data() {
        QTest::addColumn<bool>("opening");
        QTest::newRow("opening") << true;
        QTest::newRow("saving-file") << false;
    }

    void tutorial_dismissal_waits_for_profile() {
        QFETCH(bool, opening);
        TestDesktop desktop;
        if (!opening)
            QTRY_VERIFY(desktop.service->is_ready());
        desktop.trigger("tutorial");
        auto *dialog = desktop.window->findChild<QDialog *>("tutorial");
        QVERIFY(dialog);
        if (opening) {
            QVERIFY(!desktop.service->is_ready());
        } else {
            desktop.service->files->set_saved(desktop.file("notes.txt", "notes"), true);
            QVERIFY(desktop.service->profile_busy());
        }
        dialog->reject();
        QTRY_VERIFY(desktop.service->is_ready() && !desktop.service->profile_busy());
        QVERIFY(!desktop.service->is_first_run());
        QVERIFY(desktop.service->settings.value("onboarding/completed").toBool());
        desktop.reopen();
        QTRY_VERIFY(desktop.service->is_ready());
        QVERIFY(!desktop.service->is_first_run());
    }

    void first_run_tutorial_data() {
        QTest::addColumn<QString>("dismissal");
        QTest::newRow("close") << QString("close");
        QTest::newRow("escape") << QString("escape");
        QTest::newRow("skip") << QString("skip");
        QTest::newRow("finish") << QString("finish");
    }

    void first_run_tutorial() {
        QFETCH(QString, dismissal);
        QTranslator translator;
        if (qEnvironmentVariableIsSet("FORADECK_TEST_TRANSLATION")) {
            QVERIFY(translator.load(qEnvironmentVariable("FORADECK_TEST_TRANSLATION")));
            qApp->installTranslator(&translator);
        }
        TestDesktop desktop;
        const auto tutorial = [&] { return desktop.window->findChild<QDialog *>("tutorial"); };
        if (dismissal == "escape") {
            QTRY_VERIFY(desktop.service->is_ready());
            desktop.service->settings.setValue("onboarding/completed", true);
            QVERIFY(!tutorial());
        }
        desktop.window->show_library();
        QTRY_VERIFY(tutorial() && tutorial()->isVisible());
        QVERIFY(desktop.service->is_first_run());
        QVERIFY(!desktop.window->findChild<QDialog *>("welcome"));
        auto *dialog = tutorial();
        desktop.trigger("tutorial");
        QCOMPARE(desktop.window->findChildren<QDialog *>("tutorial").size(), 1);
        if (dismissal == "close") {
            QVERIFY(dialog->close());
        } else if (dismissal == "escape") {
            QTest::keyClick(dialog, Qt::Key_Escape);
        } else if (dismissal == "skip") {
            auto *skip = dialog->findChild<QPushButton *>("tutorial_skip");
            QVERIFY(skip && skip->isVisible() && skip->isEnabled());
            QTest::mouseClick(skip, Qt::LeftButton);
            QVERIFY(!dialog->isVisible());
            QVERIFY(desktop.service->catalog().applications.isEmpty());
            QVERIFY(!desktop.service->files->is_enabled());
        } else {
            auto *surface = dialog->findChild<QFrame *>("tutorial_surface");
            auto *pages = dialog->findChild<QStackedWidget *>();
            auto *bar = dialog->findChild<QProgressBar *>("tutorial_progress");
            auto *next = dialog->findChild<QPushButton *>("tutorial_next");
            auto *back = dialog->findChild<QPushButton *>("tutorial_back");
            QVERIFY(surface && pages && bar && next && back);
            QVERIFY(surface->property("card").toBool());
            QVERIFY(!back->isEnabled());
            QCOMPARE(bar->maximum(), pages->count());
            next->click();
            back->click();
            QCOMPARE(pages->currentIndex(), 0);
            bool plugins = false;
            const auto initial_size = dialog->size();
            for (int step = 0; step < pages->count(); ++step) {
                QCOMPARE(pages->currentIndex(), step);
                QCOMPARE(bar->value(), step + 1);
                auto *page = qobject_cast<QScrollArea *>(pages->currentWidget());
                QVERIFY(page);
                for (auto *text : page->findChildren<QLabel *>())
                    plugins |= text->text() == QCoreApplication::translate("Fora.Deck", "Add plugins and themes");
                for (const auto size : {initial_size, dialog->minimumSize()}) {
                    dialog->resize(size);
                    QCoreApplication::processEvents();
                    QCOMPARE(page->horizontalScrollBar()->maximum(), 0);
                    QVERIFY(dialog->rect().contains(next->geometry()));
                    capture_widget(dialog, QString("tour-%1-%2.png").arg(step + 1).arg(size.width()));
                }
                next->click();
            }
            QVERIFY(plugins);
            QVERIFY(!dialog->isVisible());
        }
        // Restart immediately to exercise shutdown with a pending database write.
        desktop.service->settings.setValue("onboarding/completed", false);
        desktop.reopen();
        desktop.window->show_library();
        QTRY_VERIFY(desktop.service->is_ready());
        QVERIFY(!desktop.service->is_first_run());
        QVERIFY(!tutorial());
        desktop.trigger("tutorial");
        QTRY_VERIFY(tutorial() && tutorial()->isVisible());
        tutorial()->reject();
        QVERIFY(!desktop.service->is_first_run());
    }

    void large_text_keeps_navigation_and_plugin_actions_separate() {
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        auto *tag_search = desktop.window->findChild<QLineEdit *>("tag_search");
        QVERIFY(tag_search && !tag_search->isVisible());
        QVERIFY(desktop.service->save_tag({}, "Work"));
        QTRY_VERIFY(tag_search->isVisible());
        desktop.service->settings.setValue("appearance/text_scale", 200);
        desktop.service->settings.setValue("appearance/theme", "light");
        emit desktop.service->appearance_changed();
        desktop.service->navigate("plugins");
        auto *navigation = desktop.window->findChild<QScrollArea *>("navigation");
        auto *page = desktop.window->findChild<QWidget *>("plugins_page");
        QVERIFY(navigation && page);
        auto *brand = navigation->findChild<QLabel *>("brand_wordmark");
        auto *tabs = page->findChild<QTabBar *>("application_options_tabs");
        auto *reload = page->findChild<QPushButton *>("refresh_plugins");
        auto *add = page->findChild<QPushButton *>("add_plugin_manifest");
        QVERIFY(brand && tabs && reload && add);
        for (const auto size : {QSize(960, 640), QSize(1280, 720)}) {
            desktop.window->resize(size);
            desktop.service->notify("Plugin notification");
            QCoreApplication::processEvents();
            capture_widget(desktop.window.get(), "plugins-" + QString::number(size.width()) + ".png");
            QVERIFY(brand->height() >= brand->minimumSizeHint().height());
            QCOMPARE(navigation->horizontalScrollBar()->maximum(), 0);
            QVERIFY(navigation->verticalScrollBar()->maximum() > 0);
            int bottom = brand->geometry().bottom();
            for (auto *button :
                 navigation->widget()->findChildren<QPushButton *>(QString{}, Qt::FindDirectChildrenOnly)) {
                if (!button->property("navigation_section").isValid())
                    continue;
                QVERIFY(button->y() > bottom);
                bottom = button->geometry().bottom();
            }
            QVERIFY(navigation->findChild<QLineEdit *>()->y() > bottom);
            QVERIFY(!reload->geometry().intersects(add->geometry()));
            QVERIFY(tabs->y() > qMax(reload->geometry().bottom(), add->geometry().bottom()));
        }
    }

    void typing_skips_inactive_tag_suggestions() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        app_record record;
        record.name = "Editor";
        record.path = desktop.application_file("editor");
        record.tags = {"Work"};
        QVERIFY(service.save_application(record));
        QTRY_COMPARE(service.catalog().tags.size(), 1);
        auto *input = desktop.window->findChild<QLineEdit *>("search_input");
        auto *suggestions = desktop.window->findChild<QComboBox *>("search_tag_suggestions");
        QVERIFY(input && suggestions);
        QSignalSpy inserts(suggestions->model(), &QAbstractItemModel::rowsInserted);
        input->setFocus();
        QTest::keyClicks(input, "editor #Work");
        QTRY_COMPARE(service.filter.text(), input->text());
        QCOMPARE(service.filter.rowCount(), 1);
        QTest::keyClicks(input, " -#Work");
        QTRY_COMPARE(service.filter.rowCount(), 0);
        if (!suggestions->isEnabled() && !suggestions->isVisible())
            QCOMPARE(inserts.size(), 0);
    }

    void application_editor_counts_tag_assignments_per_application() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        app_record record;
        record.name = "Editor";
        record.path = desktop.application_file("editor");
        record.tags = {"Work", "Paper"};
        QVERIFY(service.save_application(record));
        QTRY_COMPARE(service.catalog().applications.size(), 1);
        const auto id = service.catalog().applications.first().id;
        record.name = "Viewer";
        record.path = desktop.application_file("viewer");
        record.tags = {"work"};
        QVERIFY(service.save_application(record));
        QTRY_COMPARE(service.catalog().applications.size(), 2);
        QVERIFY(service.save_tag({}, "Unused"));
        QTRY_COMPARE(service.catalog().tags.size(), 3);
        service.select(id);
        desktop.trigger("edit_application");
        auto *tags = desktop.window->findChild<QListWidget *>("application_editor_tags");
        QVERIFY(tags);
        QCOMPARE(tags->count(), 3);
        const QHash<QString, int> counts{{"work", 2}, {"paper", 1}, {"unused", 0}};
        for (int i = 0; i < tags->count(); ++i) {
            const auto *item = tags->item(i);
            const auto name = item->data(Qt::UserRole).toString();
            const auto count = counts.value(tag_name_key(name), -1);
            QVERIFY(count >= 0);
            QCOMPARE(item->text(), QString("#%1 (%2)").arg(name).arg(count));
            QCOMPARE(item->checkState(), count ? Qt::Checked : Qt::Unchecked);
        }
    }

    void application_editor_keeps_library_fields_in_view_when_tabbing() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        app_record record;
        record.name = "Editor";
        record.path = desktop.application_file("editor");
        record.tags = {"Work", "Paper", "Design", "Music", "Tools"};
        QVERIFY(service.save_application(record));
        QTRY_COMPARE(service.catalog().applications.size(), 1);
        service.select(service.catalog().applications.first().id);
        desktop.trigger("edit_application");
        auto *dialog = desktop.window->findChild<QDialog *>("application_editor");
        QVERIFY(dialog);
        auto *body = dialog->findChild<QScrollArea *>();
        auto *tabs = dialog->findChild<QTabBar *>("application_options_tabs");
        auto *aliases = dialog->findChild<QPlainTextEdit *>("application_aliases");
        auto *tags = dialog->findChild<QListWidget *>("application_editor_tags");
        auto *buttons = dialog->findChild<QDialogButtonBox *>();
        QVERIFY(body && tabs && aliases && tags && buttons);
        body->setMaximumHeight(tags->height() + 100);
        for (auto *button : dialog->findChildren<QPushButton *>())
            if (button->text() == QCoreApplication::translate("Fora.Deck", "More options"))
                button->click();
        tabs->setCurrentIndex(1);
        QTRY_VERIFY(aliases->isVisible() && body->verticalScrollBar()->maximum() > 0);
        const auto visible = [body](QWidget *field) {
            return body->viewport()->rect().contains(QRect(field->mapTo(body->viewport(), QPoint{}), field->size()));
        };
        auto *save = buttons->button(QDialogButtonBox::Save);
        save->setFocus();
        QTRY_VERIFY(save->hasFocus());
        body->verticalScrollBar()->setValue(0);
        QTest::keyClick(save, Qt::Key_Tab, Qt::ShiftModifier);
        QTRY_VERIFY(aliases->hasFocus());
        QTRY_VERIFY(visible(aliases));
        tabs->setFocus();
        for (int step = 0; step < 3; ++step)
            QTest::keyClick(QApplication::focusWidget(), Qt::Key_Tab);
        QTRY_VERIFY(tags->hasFocus());
        QTRY_VERIFY(visible(tags));
    }

    void navigation_reuses_tag_rows_until_their_source_changes() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        app_record record;
        record.name = "Editor";
        record.path = desktop.application_file("editor");
        record.tags = {"Work"};
        QVERIFY(service.save_application(record));
        auto *tags = desktop.window->findChild<QListWidget *>("tag_list");
        QVERIFY(tags);
        QTRY_COMPARE(tags->count(), 1);
        const auto count = [tags] { return tags->item(0)->data(Qt::UserRole + 1).toInt(); };
        QCOMPARE(count(), 1);
        QPersistentModelIndex row = tags->model()->index(0, 0);
        service.navigate("plugins");
        service.navigate("workspaces");
        service.navigate("favorites");
        service.navigate("library", "Work");
        QVERIFY(row.isValid());
        QVERIFY(tags->item(0)->isSelected());

        const auto path = desktop.file("note.txt", "notes");
        service.files->update_metadata(path, {"Work", "work"}, false);
        service.files->update_metadata(desktop.file("other.txt", "other"), {"WORK"}, false);
        desktop.enable_file_search();
        QCOMPARE(tags->count(), 1);
        QCOMPARE(count(), 2);
        service.files->update_metadata(path, {}, false);
        QCOMPARE(count(), 1);
        service.files->update_metadata(path, {"work"}, false);
        QCOMPARE(count(), 2);
        service.navigate("scenarios");
        QCOMPARE(count(), 1);
        QVERIFY(tags->selectedItems().isEmpty());
    }

    void library_health_requires_a_visible_selected_application() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        app_record record;
        record.name = "Notes";
        record.path = desktop.application_file("notes");
        QVERIFY(!record.path.isEmpty());
        QVERIFY(service.save_application(record));
        QTRY_COMPARE(service.catalog().applications.size(), 1);
        QTRY_VERIFY(!service.profile_busy());
        QVERIFY(QFile::rename(record.path, record.path + ".moved"));
        service.refresh_availability();
        QTRY_VERIFY(!service.catalog().applications.front().available);
        QTRY_VERIFY(!service.profile_busy());
        desktop.trigger("library_health");
        auto *dialog = desktop.window->findChild<QDialog *>("library_health");
        QVERIFY(dialog);
        auto *table = dialog->findChild<QTableWidget *>("library_health_applications");
        auto *tabs = dialog->findChild<QTabWidget *>();
        QVERIFY(table && tabs && table->rowCount() == 1);
        QPushButton *locate = nullptr;
        for (auto *button : dialog->findChildren<QPushButton *>())
            if (button->text() == QCoreApplication::translate("Fora.Deck", "Locate application…"))
                locate = button;
        QVERIFY(locate);
        table->setCurrentCell(0, 0);
        QVERIFY(locate->isEnabled());
        table->clearSelection();
        QCOMPARE(table->currentRow(), 0);
        QVERIFY(!locate->isEnabled());
        table->selectRow(0);
        QVERIFY(locate->isEnabled());
        tabs->setCurrentIndex(1);
        QVERIFY(!locate->isEnabled());
        tabs->setCurrentIndex(0);
        QVERIFY(locate->isEnabled());
        table->setFocus(Qt::TabFocusReason);
        QTRY_COMPARE(dialog->focusWidget(), table);
        QTest::keyClick(table, Qt::Key_Tab);
        QVERIFY(dialog->focusWidget() != table);
        QVERIFY(locate->isEnabled());
        table->setFocus(Qt::BacktabFocusReason);
        QTest::keyClick(table, Qt::Key_Backtab, Qt::ShiftModifier);
        QVERIFY(dialog->focusWidget() != table);
    }

    void library_health_buttons_fit_at_large_text_sizes() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        service.settings.setValue("appearance/text_scale", 200);
        emit service.appearance_changed();
        desktop.trigger("library_health");
        auto *dialog = desktop.window->findChild<QDialog *>("library_health");
        QVERIFY(dialog);
        dialog->resize(dialog->minimumSize());
        QCoreApplication::processEvents();
        auto *table = dialog->findChild<QTableWidget *>("library_health_applications");
        QVERIFY(table && table->viewport()->height() >= table->fontMetrics().height());
        int actions = 0;
        for (auto *button : dialog->findChildren<QPushButton *>()) {
            if (!button->isVisible())
                continue;
            ++actions;
            QVERIFY2(button->width() >= button->minimumSizeHint().width(), qPrintable(button->text()));
        }
        QVERIFY(actions >= 5);
    }

    void path_recovery_preview_keeps_column_titles_readable() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        service.settings.setValue("appearance/text_scale", 200);
        emit service.appearance_changed();
        desktop.trigger("library_health");
        auto *health = desktop.window->findChild<QDialog *>("library_health");
        QVERIFY(health);
        QPushButton *recover = nullptr;
        for (auto *button : health->findChildren<QPushButton *>())
            if (button->text() == QCoreApplication::translate("Fora.Deck", "Recover moved folder…"))
                recover = button;
        QVERIFY(recover && recover->isEnabled());
        QTemporaryDir source;
        QTemporaryDir destination;
        QVERIFY(source.isValid() && destination.isValid());
        int attempts = 0;
        QTimer pick;
        connect(&pick, &QTimer::timeout, &pick, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog || dialog == health)
                return;
            if (++attempts > 60) {
                dialog->reject();
                return;
            }
            if (auto *input = qobject_cast<QInputDialog *>(dialog)) {
                input->setTextValue(source.path());
                input->accept();
            } else if (auto *chooser = qobject_cast<QFileDialog *>(dialog)) {
                chooser->setDirectory(destination.path());
                dialog->accept();
            }
        });
        pick.start(35);
        recover->click();
        pick.stop();
        auto *preview = health->findChild<QDialog *>(QString{}, Qt::FindDirectChildrenOnly);
        QVERIFY(preview && preview->isVisible());
        auto *table = preview->findChild<QTableWidget *>();
        QVERIFY(table && table->columnCount() == 6);
        for (int col = 0; col < table->columnCount(); ++col) {
            const auto title = table->horizontalHeaderItem(col)->text();
            QVERIFY2(table->columnWidth(col) >= table->horizontalHeader()->fontMetrics().horizontalAdvance(title),
                     qPrintable(title));
        }
    }

    void automatic_tag_color_is_independent_of_tag_order() {
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        desktop.service->save_tag({}, "Work");
        auto *tags = desktop.window->findChild<QListWidget *>("tag_list");
        QVERIFY(tags);
        QTRY_COMPARE(tags->count(), 1);
        const auto hue = tags->item(0)->data(Qt::UserRole + 3).toInt();
        QVERIFY(hue > 0);
        desktop.service->save_tag({}, "Archive");
        QTRY_COMPARE(tags->count(), 2);
        QCOMPARE(tags->item(1)->data(Qt::UserRole).toString(), QStringLiteral("Work"));
        QCOMPARE(tags->item(1)->data(Qt::UserRole + 3).toInt(), hue);
        desktop.reopen();
        tags = desktop.window->findChild<QListWidget *>("tag_list");
        QVERIFY(tags);
        QTRY_COMPARE(tags->count(), 2);
        QCOMPARE(tags->item(1)->data(Qt::UserRole + 3).toInt(), hue);
        desktop.service->remove_tag("Archive");
        QTRY_COMPARE(tags->count(), 1);
        QCOMPARE(tags->item(0)->data(Qt::UserRole + 3).toInt(), hue);
        QVERIFY(desktop.service->settings.value("appearance/tags").toMap().isEmpty());
    }

    void sidebar_tag_style_survives_rename_and_restart() {
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        desktop.service->save_tag({}, "work");
        auto *tags = desktop.window->findChild<QListWidget *>("tag_list");
        QVERIFY(tags);
        QTRY_COMPARE(tags->count(), 1);
        const auto choose = [tags](const QVariant &value) {
            QTimer::singleShot(0, tags, [value] {
                auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
                if (!menu)
                    return;
                for (auto *entry : menu->actions()) {
                    auto *submenu = entry->menu();
                    if (!submenu)
                        continue;
                    for (auto *option : submenu->actions()) {
                        if (option->data() != value)
                            continue;
                        menu->setActiveAction(entry);
                        QTest::keyClick(menu, Qt::Key_Right);
                        submenu->setActiveAction(option);
                        QTest::keyClick(submenu, Qt::Key_Return);
                        return;
                    }
                }
                menu->close();
            });
            emit tags->customContextMenuRequested(tags->visualItemRect(tags->item(0)).center());
        };
        choose(QStringLiteral("keyboard"));
        choose(207);
        desktop.service->save_tag("work", "Office");
        QTRY_COMPARE(tags->item(0)->data(Qt::UserRole).toString(), QStringLiteral("Office"));
        desktop.reopen();
        tags = desktop.window->findChild<QListWidget *>("tag_list");
        QVERIFY(tags);
        QTRY_COMPARE(tags->count(), 1);
        QCOMPARE(tags->item(0)->data(Qt::UserRole + 2).toString(), QStringLiteral("keyboard"));
        QCOMPARE(tags->item(0)->data(Qt::UserRole + 3).toInt(), 207);
        desktop.service->remove_tag("Office");
        QTRY_COMPARE(tags->count(), 0);
        QVERIFY(desktop.service->settings.value("appearance/tags").toMap().isEmpty());
    }

    void document_drop_is_local_and_requires_confirmation() {
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        desktop.service->navigate("files");
        auto *launcher = desktop.window->findChild<QPushButton *>("contextual_add");
        QVERIFY(launcher);
        QCOMPARE(launcher->text(), QString("Add"));
        QVERIFY(!desktop.window->findChild<QPushButton *>("contextual_add_menu"));
        QVERIFY(!desktop.window->findChild<QPushButton *>("discover_applications"));
        auto *actions = desktop.window->findChild<QPushButton *>("library_actions");
        auto *discover = desktop.window->findChild<QAction *>("discover");
        QVERIFY(actions && actions->menu() && discover && actions->menu()->actions().contains(discover));
        capture_widget(desktop.window.get(), "my-files.png");
        const auto path = desktop.file("notes.txt", "notes");
        QVERIFY(!path.isEmpty());
        launcher->click();
        auto *intake = desktop.window->findChild<QDialog *>("add_items_dialog");
        QVERIFY(intake);
        capture_widget(intake, "add.png");
        auto *intake_zone = intake->findChild<QWidget *>("file_drop_zone");
        QVERIFY(intake_zone);
        const auto local = QUrl::fromLocalFile(path);
        QVERIFY(drop_urls(intake_zone, {local, local}));
        auto *dialog = desktop.window->findChild<QDialog *>("add_files_dialog");
        QVERIFY(dialog);
        auto *zone = dialog->findChild<QWidget *>("file_drop_zone");
        auto *draft = dialog->findChild<QTreeWidget *>("add_files_draft");
        QVERIFY(zone);
        QVERIFY(draft);
        QTRY_VERIFY(dialog->findChild<QPushButton *>("confirm_add_files")->isEnabled());
        QVERIFY(!drop_urls(zone, {local, QUrl("https://example.invalid/file.txt")}));
        QVERIFY(!drop_urls(zone, {local}, Qt::MoveAction));
        QSignalSpy applications(desktop.service.get(), &DesktopService::application_resolved);
        QSignalSpy previews(desktop.service.get(), &DesktopService::catalog_preview_ready);
        QSignalSpy notices(desktop.service.get(), &DesktopService::saved_files_notice);
        QTRY_COMPARE(draft->topLevelItemCount(), 1);
        capture_widget(dialog, "add-files.png");
        QVERIFY(desktop.service->files->persisted_saved_paths().isEmpty());
        dialog->reject();
        QTRY_VERIFY(!desktop.window->findChild<QDialog *>("add_files_dialog"));
        QVERIFY(desktop.service->files->persisted_saved_paths().isEmpty());
        launcher->click();
        intake = desktop.window->findChild<QDialog *>("add_items_dialog");
        QVERIFY(intake);
        QVERIFY(choose_file_with_keyboard(intake, path));
        dialog = desktop.window->findChild<QDialog *>("add_files_dialog");
        QVERIFY(dialog);
        auto *buttons = dialog->findChild<QDialogButtonBox *>();
        QVERIFY(buttons);
        QCOMPARE(buttons->buttons().size(), 2);
        auto *add = dialog->findChild<QPushButton *>("confirm_add_files");
        QVERIFY(add);
        QTRY_VERIFY(add->isEnabled());
        add->click();
        dialog->reject();
        QTRY_COMPARE(notices.size(), 1);
        QTRY_VERIFY(!desktop.window->findChild<QDialog *>("add_files_dialog"));
        QCOMPARE(desktop.service->files->persisted_saved_paths(), QStringList{FileManager::saved_path_identity(path)});
        QVERIFY(desktop.service->catalog().applications.isEmpty());
        QVERIFY(!desktop.service->files->is_enabled());
        QCOMPARE(applications.size(), 0);
        QCOMPARE(previews.size(), 0);
    }

    void file_draft_ignores_a_deselected_document() {
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        const auto first = desktop.file("invoice.txt", "a");
        const auto second = desktop.file("report.txt", "b");
        QVERIFY(!first.isEmpty() && !second.isEmpty());
        desktop.trigger("add_items");
        auto *intake = desktop.window->findChild<QDialog *>("add_items_dialog");
        QVERIFY(intake);
        auto *zone = intake->findChild<QWidget *>("file_drop_zone");
        QVERIFY(zone);
        QVERIFY(drop_urls(zone, {QUrl::fromLocalFile(first), QUrl::fromLocalFile(second)}));
        auto *dialog = desktop.window->findChild<QDialog *>("add_files_dialog");
        QVERIFY(dialog);
        auto *list = dialog->findChild<QTreeWidget *>("add_files_draft");
        auto *add = dialog->findChild<QPushButton *>("confirm_add_files");
        QVERIFY(list && add);
        QTRY_VERIFY(add->isEnabled());
        QCOMPARE(list->topLevelItemCount(), 2);
        const auto buttons = dialog->findChildren<QPushButton *>();
        const auto remove = std::ranges::find_if(buttons, [](const auto *button) {
            return button->text() == QCoreApplication::translate("Fora.Deck", "Remove from selection");
        });
        QVERIFY(remove != buttons.end());
        auto *item = list->topLevelItem(0);
        list->setCurrentItem(item);
        QVERIFY((*remove)->isEnabled());
        item->setSelected(false);
        (*remove)->click();
        QCOMPARE(list->topLevelItemCount(), 2);
        QVERIFY(!(*remove)->isEnabled());
        item->setSelected(true);
        QVERIFY((*remove)->isEnabled());
        (*remove)->click();
        QCOMPARE(list->topLevelItemCount(), 1);
        QCOMPARE(list->topLevelItem(0)->data(0, Qt::UserRole).toString(), FileManager::saved_path_identity(second));
        QVERIFY(!(*remove)->isEnabled());
    }

    void mixed_selection_opens_both_drafts() {
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        const auto program = desktop.application_file("test-program");
        const auto notes = desktop.file("notes.txt", "notes");
        QVERIFY(!program.isEmpty() && !notes.isEmpty());
        auto *launcher = desktop.window->findChild<QPushButton *>("contextual_add");
        QVERIFY(launcher);
        launcher->click();
        auto *intake = desktop.window->findChild<QDialog *>("add_items_dialog");
        QVERIFY(intake);
        auto *zone = intake->findChild<QWidget *>("file_drop_zone");
        QVERIFY(zone);
        QVERIFY(drop_urls(zone, {QUrl::fromLocalFile(program), QUrl::fromLocalFile(notes)}));
        auto *files = desktop.window->findChild<QDialog *>("add_files_dialog");
        QVERIFY(files);
        QVERIFY(!desktop.window->findChild<QDialog *>("application_editor"));
        files->reject();
        QTRY_VERIFY(!desktop.window->findChild<QDialog *>("add_files_dialog"));
        QVERIFY(!desktop.window->findChild<QDialog *>("application_editor"));

        QVERIFY(drop_urls(desktop.window.get(), {QUrl::fromLocalFile(program), QUrl::fromLocalFile(notes)}));
        files = desktop.window->findChild<QDialog *>("add_files_dialog");
        QVERIFY(files);
        auto *skip = files->findChild<QPushButton *>("skip_add_files");
        QVERIFY(skip);
        skip->click();
        auto *editor = desktop.window->findChild<QDialog *>("application_editor");
        QVERIFY(editor);
        QTRY_VERIFY(!editor->property("resolve_request_id").isValid());
        auto *target = editor->findChild<QLineEdit *>("application_path");
        QVERIFY(target);
        QCOMPARE(FileManager::saved_path_identity(target->text()), FileManager::saved_path_identity(program));
        editor->reject();
        QVERIFY(desktop.service->catalog().applications.isEmpty());
        QVERIFY(desktop.service->files->persisted_saved_paths().isEmpty());
    }

#ifdef Q_OS_LINUX
    void discovery_selection_survives_restart_data() {
        QTest::addColumn<bool>("remember_unchecked");
        QTest::addColumn<QString>("startup");
        QTest::newRow("offer again") << false << QString("library");
        QTest::newRow("overlay") << false << QString("overlay");
        QTest::newRow("tray") << false << QString("tray");
        QTest::newRow("remember exclusions") << true << QString("library");
    }

    void discovery_selection_survives_restart() {
        QFETCH(bool, remember_unchecked);
        QFETCH(QString, startup);
        QTemporaryDir discovery_home;
        QVERIFY(discovery_home.isValid());
        const auto previous_home = qgetenv("HOME");
        const auto previous_data_home = qgetenv("XDG_DATA_HOME");
        const auto previous_data_dirs = qgetenv("XDG_DATA_DIRS");
        const auto restore_environment = qScopeGuard([&] {
            previous_home.isNull() ? qunsetenv("HOME") : qputenv("HOME", previous_home);
            previous_data_home.isNull() ? qunsetenv("XDG_DATA_HOME") : qputenv("XDG_DATA_HOME", previous_data_home);
            previous_data_dirs.isNull() ? qunsetenv("XDG_DATA_DIRS") : qputenv("XDG_DATA_DIRS", previous_data_dirs);
        });
        QVERIFY(qputenv("HOME", QFile::encodeName(discovery_home.path())));
        QVERIFY(qputenv("XDG_DATA_HOME", QFile::encodeName(discovery_home.path())));
        QVERIFY(qputenv("XDG_DATA_DIRS", QFile::encodeName(discovery_home.filePath("system"))));
        QVERIFY(QDir().mkpath(discovery_home.filePath("applications")));
        for (const auto *name : {"Keep", "Skip"}) {
            QFile entry(discovery_home.filePath(QString("applications/%1.desktop").arg(name)));
            QVERIFY(entry.open(QIODevice::WriteOnly));
            const auto data = QByteArray("[Desktop Entry]\nType=Application\nExec=/bin/true\nName=") + name + '\n';
            QCOMPARE(entry.write(data), data.size());
        }

        TestDesktop desktop;
        desktop.service->settings.setValue("sources/registry", false);
        desktop.service->settings.setValue("sources/start_menu", true);
        QTRY_VERIFY(desktop.service->is_ready());
        const auto review = [&] { return desktop.window->findChild<QDialog *>("catalog_review"); };
        const auto table = [&] { return review()->findChild<QTableWidget *>("catalog_review_table"); };
        const auto button = [&](const QDialogButtonBox::StandardButton type) {
            return review()->findChild<QDialogButtonBox *>()->button(type);
        };
        const auto remember = [&] { return review()->findChild<QCheckBox *>(); };

        desktop.service->discover(false);
        QTRY_VERIFY(review());
        QCOMPARE(table()->rowCount(), 2);
        QVERIFY(remember()->isChecked());
        for (int row = 0; row < table()->rowCount(); ++row)
            table()->item(row, 0)->setCheckState(Qt::Unchecked);
        button(QDialogButtonBox::Cancel)->click();
        QTRY_VERIFY(!desktop.service->is_discovering() && !review());
        QVERIFY(desktop.service->catalog().applications.isEmpty());
        QVERIFY(!desktop.service->settings.contains("sources/excluded_configurations"));

        desktop.service->discover(false);
        QTRY_VERIFY(review());
        QCOMPARE(table()->rowCount(), 2);
        for (int row = 0; row < table()->rowCount(); ++row) {
            auto *item = table()->item(row, 0);
            item->setCheckState(item->text() == "Keep" ? Qt::Checked : Qt::Unchecked);
        }
        remember()->setChecked(remember_unchecked);
        button(QDialogButtonBox::Ok)->click();
        QTRY_VERIFY(!desktop.service->is_discovering() && !review());
        QTRY_COMPARE(desktop.service->catalog().applications.size(), 1);
        QCOMPARE(desktop.service->catalog().applications.front().name, QString("Keep"));
        QCOMPARE(desktop.service->settings.value("sources/excluded_configurations").toStringList().size(),
                 remember_unchecked ? 1 : 0);
        QVERIFY(!desktop.service->settings.contains("sources/dismissed_targets"));

        desktop.service->settings.setValue("onboarding/completed", true);
        desktop.service->settings.sync();
        desktop.service->complete_first_run();
        desktop.reopen();
        if (startup != "library") {
            if (startup == "tray")
                desktop.window->hide();
            else
                desktop.window->show_overlay();
            QTRY_VERIFY(desktop.service->is_reviewing());
            QVERIFY(!review());
            desktop.window->show_library();
        }
        if (remember_unchecked) {
            QTRY_VERIFY(!desktop.service->is_discovering() && !desktop.service->discovery_report().isEmpty());
            QVERIFY(!review());
        } else {
            QTRY_VERIFY(review());
            QVERIFY(desktop.service->is_startup_scan());
            QCOMPARE(table()->rowCount(), 1);
            QCOMPARE(table()->item(0, 0)->text(), QString("Skip"));
            table()->item(0, 0)->setCheckState(Qt::Unchecked);
            remember()->setChecked(false);
            button(QDialogButtonBox::Ok)->click();
            QTRY_VERIFY(!desktop.service->is_discovering() && !review());
            QVERIFY(!desktop.service->settings.contains("sources/excluded_configurations"));
        }
        QCOMPARE(desktop.service->catalog().applications.size(), 1);
        QCOMPARE(desktop.service->catalog().applications.front().name, QString("Keep"));
        QVERIFY(!desktop.service->settings.contains("sources/dismissed_targets"));
    }
#endif

    void undo_removal_preserves_existing_discovery_exclusions() {
        TestDesktop desktop;
        desktop.service->settings.setValue("sources/registry", false);
        desktop.service->settings.setValue("sources/start_menu", false);
        QTRY_VERIFY(desktop.service->is_ready());
        desktop.service->discover(true);
        QVERIFY(desktop.service->is_discovering());
        QTRY_VERIFY(!desktop.service->is_discovering() && !desktop.service->discovery_report().isEmpty());
        QVERIFY(desktop.service->discovery_report().contains(
            QCoreApplication::translate("Fora.Deck", "Scan complete. Removed: %1.").arg(0)));
        app_record first;
        first.name = "First";
        first.path = desktop.application_file("first-program");
        QVERIFY(!first.path.isEmpty());
        app_record second;
        second.name = "Second";
        second.path = desktop.application_file("second-program");
        QVERIFY(!second.path.isEmpty());
        const auto existing_exclusion = Application::target_key(first);
        const auto added_exclusion = Application::target_key(second);
        desktop.service->settings.setValue("sources/dismissed_targets", QStringList{existing_exclusion});
        desktop.service->save_application(first);
        desktop.service->save_application(second);
        QTRY_COMPARE(desktop.service->catalog().applications.size(), 2);
        const auto &applications = desktop.service->catalog().applications;
        desktop.service->remove_applications({applications.front().id, applications.back().id});
        QTRY_VERIFY(desktop.service->catalog().applications.isEmpty() && desktop.service->can_undo_removal());
        QCOMPARE(desktop.service->settings.value("sources/dismissed_targets").toStringList(),
                 (QStringList{existing_exclusion, added_exclusion}));

        desktop.service->undo_removal();
        QTRY_COMPARE(desktop.service->catalog().applications.size(), 2);
        QTRY_COMPARE(desktop.service->settings.value("sources/dismissed_targets").toStringList(),
                     QStringList{existing_exclusion});
    }

    void inspector_refreshes_when_the_same_text_changes_target_type() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        // Imported Steam records may carry a relative installation folder that matches another AppID.
        const QJsonArray rows{
            QJsonObject{{"name", "Alpha"}, {"path", "570"}, {"target_kind", "steam"}},
            QJsonObject{
                {"name", "Beta"}, {"path", "730"}, {"target_kind", "steam"}, {"installation_directory", "570"}}};
        const QJsonDocument data(QJsonObject{{"format", 1}, {"applications", rows}});
        service.import_catalog(desktop.file("steam.json", data.toJson()));
        auto *window = desktop.window.get();
        QTRY_VERIFY(window->findChild<QDialog *>("catalog_review"));
        auto *dialog = window->findChild<QDialog *>("catalog_review");
        auto *buttons = dialog->findChild<QDialogButtonBox *>();
        QVERIFY(buttons);
        buttons->button(QDialogButtonBox::Ok)->click();
        QTRY_COMPARE(service.catalog().applications.size(), 2);
        auto *text = window->findChild<QTextEdit *>("inspector_application_path");
        QVERIFY(text);
        auto weight = [text] {
            auto cursor = text->textCursor();
            cursor.setPosition(1);
            return cursor.charFormat().fontWeight();
        };
        const auto &records = service.catalog().applications;
        const auto alpha = records.first().path == "570" ? records.first().id : records.last().id;
        const auto beta = records.first().path == "730" ? records.first().id : records.last().id;
        service.select(alpha);
        QTRY_COMPARE(text->toPlainText(), QStringLiteral("570"));
        QCOMPARE(text->accessibleName(), QCoreApplication::translate("Fora.Deck", "Launch target"));
        const auto plain = weight();
        service.select(beta);
        QTRY_COMPARE(text->accessibleName(), QCoreApplication::translate("Fora.Deck", "Application path"));
        QCOMPARE(text->toPlainText(), QStringLiteral("570"));
        QCOMPARE(weight(), static_cast<int>(QFont::DemiBold));
        text->selectAll();
        text->copy();
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("570"));
        service.select(alpha);
        QTRY_COMPARE(text->accessibleName(), QCoreApplication::translate("Fora.Deck", "Launch target"));
        QCOMPARE(weight(), plain);
    }

    void catalog_filter_keeps_hidden_selections() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        const auto target = desktop.application_file("editor");
        const QJsonArray rows{QJsonObject{{"name", "Editor"}, {"path", target}},
                              QJsonObject{{"name", "Draft"}, {"path", target}, {"arguments", "Review.txt"}}};
        const QJsonDocument data(QJsonObject{{"format", 1}, {"applications", rows}});
        service.import_catalog(desktop.file("catalog.json", data.toJson()));
        auto *window = desktop.window.get();
        QTRY_VERIFY(window->findChild<QDialog *>("catalog_review"));
        auto *dialog = window->findChild<QDialog *>("catalog_review");
        auto *search = dialog->findChild<QLineEdit *>();
        auto *table = dialog->findChild<QTableWidget *>("catalog_review_table");
        QVERIFY(search && table);
        QCOMPARE(table->rowCount(), 2);
        search->setText("  REVIEW.TXT ");
        QVERIFY(table->updatesEnabled());
        const int draft = table->item(0, 0)->text() == "Draft" ? 0 : 1;
        QVERIFY(!table->isRowHidden(draft));
        QVERIFY(table->isRowHidden(1 - draft));
        const auto buttons = dialog->findChildren<QPushButton *>();
        const auto clear = std::ranges::find_if(buttons, [](const auto *item) {
            return item->text() == QCoreApplication::translate("Fora.Deck", "Clear selection");
        });
        QVERIFY(clear != buttons.end());
        (*clear)->click();
        search->clear();
        QVERIFY(table->updatesEnabled());
        QVERIFY(!table->isRowHidden(1 - draft));
        QCOMPARE(table->item(draft, 0)->checkState(), Qt::Unchecked);
        QCOMPARE(table->item(1 - draft, 0)->checkState(), Qt::Checked);
        dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
        QTRY_COMPARE(service.catalog().applications.size(), 1);
        QCOMPARE(service.catalog().applications.front().name, QString("Editor"));
    }

    void catalog_import_explains_which_details_are_replaced() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        app_record record;
        record.name = "Editor";
        record.path = desktop.application_file("editor");
        record.aliases = {"draft"};
        record.default_launch_profile = "profile:Default";
        QVERIFY(service.save_application(record));
        QTRY_COMPARE(service.catalog().applications.size(), 1);
        const QJsonObject card{{"name", "Notes"}, {"path", record.path}};
        const QJsonDocument data(QJsonObject{{"format", 1}, {"applications", QJsonArray{card}}});
        service.import_catalog(desktop.file("catalog.json", data.toJson()));
        const auto dialog = [&] { return desktop.window->findChild<QDialog *>("catalog_review"); };
        QTRY_VERIFY(dialog());
        auto *policy = dialog()->findChild<QComboBox *>();
        QVERIFY(policy && policy->isVisible());
        QCOMPARE(policy->currentIndex(), 0);
        const auto notice = QCoreApplication::translate(
            "Fora.Deck", "Replaces names, search aliases, tags, favorites and default launch profiles.");
        const auto visible = [&] {
            return std::ranges::any_of(dialog()->findChildren<QLabel *>(),
                                       [&](const QLabel *item) { return item->isVisible() && item->text() == notice; });
        };
        QVERIFY(!visible());
        policy->setCurrentIndex(1);
        QVERIFY(visible());
        QCOMPARE(policy->accessibleDescription(), notice);
        policy->setCurrentIndex(0);
        QVERIFY(!visible());
        policy->setCurrentIndex(1);
        dialog()->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Ok)->click();
        QTRY_VERIFY(service.catalog().applications.size() == 1 &&
                    service.catalog().applications.front().name == "Notes");
        QVERIFY(service.catalog().applications.front().aliases.isEmpty());
        QVERIFY(service.catalog().applications.front().default_launch_profile.isEmpty());
    }

    void removal_review_requires_explicit_selection() {
        TestDesktop desktop;
        desktop.service->settings.setValue("sources/registry", false);
        desktop.service->settings.setValue("sources/start_menu", false);
        desktop.service->settings.setValue("sources/remove_unavailable_without_icons", false);
        QTRY_VERIFY(desktop.service->is_ready());
        app_record record;
        record.name = "Uninstalled application";
        record.path = desktop.application_file("uninstalled");
        QVERIFY(!record.path.isEmpty());
        desktop.service->save_application(record);
        QTRY_VERIFY(desktop.service->settings.value("availability/verified_locations")
                        .toMap()
                        .contains(normalized_path(record.path)));
        QVERIFY(QFile::remove(record.path));
        const auto roots = desktop.service->settings.value("availability/volume_roots").toStringList();
        const auto locations = desktop.service->settings.value("availability/verified_locations").toMap();
        if (Application::removal_reason(record, roots, locations).isEmpty())
            QSKIP("The temporary directory is not on a local volume eligible for uninstall review.");
        desktop.service->discover(true);
        QTRY_VERIFY(desktop.service->is_removal_preview());
        auto *dialog = desktop.window->findChild<QDialog *>("catalog_review");
        QVERIFY(dialog);
        auto *table = dialog->findChild<QTableWidget *>("catalog_review_table");
        auto *buttons = dialog->findChild<QDialogButtonBox *>();
        QVERIFY(table && buttons);
        QCOMPARE(table->rowCount(), 1);
        auto *item = table->item(0, 0);
        auto *remove = buttons->button(QDialogButtonBox::Ok);
        QCOMPARE(item->checkState(), Qt::Unchecked);
        QVERIFY(!remove->isEnabled());
        item->setCheckState(Qt::Checked);
        QVERIFY(remove->isEnabled());
        item->setCheckState(Qt::Unchecked);
        QVERIFY(!remove->isEnabled());
        item->setCheckState(Qt::Checked);
        remove->setFocus();
        QVERIFY(buttons->button(QDialogButtonBox::Cancel)->isDefault());
        QTest::keyClick(remove, Qt::Key_Return);
        QTRY_VERIFY(!desktop.service->is_discovering());
        QCOMPARE(desktop.service->catalog().applications.size(), 1);
    }

    void application_drop_ignores_other_requests_and_can_be_cancelled() {
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        const auto path = desktop.application_file("test-program");
        const auto other = desktop.application_file("other-program");
        QVERIFY(!path.isEmpty());
        QVERIFY(!other.isEmpty());
        auto *add = desktop.window->findChild<QAction *>("add_items");
        QVERIFY(add);
        QCOMPARE(add->shortcut(), QKeySequence("Ctrl+N"));
        add->trigger();
        auto *intake = desktop.window->findChild<QDialog *>("add_items_dialog");
        QVERIFY(intake);
        auto *manual = intake->findChild<QPushButton *>("add_application_manually");
        QVERIFY(manual);
        manual->click();
        auto *dialog = desktop.window->findChild<QDialog *>("application_editor");
        QVERIFY(dialog);
        auto *zone = dialog->findChild<QWidget *>("file_drop_zone");
        auto *target = dialog->findChild<QLineEdit *>("application_path");
        QVERIFY(zone);
        QVERIFY(target);
        QVERIFY(!drop_urls(zone, {QUrl::fromLocalFile(path), QUrl::fromLocalFile(other)}));
        QVERIFY(target->text().isEmpty());
        QSignalSpy resolved(desktop.service.get(), &DesktopService::application_resolved);
        desktop.service->resolve_application(other);
        QVERIFY(drop_urls(zone, {QUrl::fromLocalFile(path)}));
        QTRY_COMPARE(resolved.size(), 2);
        QTRY_VERIFY(!dialog->property("resolve_request_id").isValid());
        QCOMPARE(QDir::cleanPath(target->text()), QDir::cleanPath(path));
        QVERIFY(desktop.service->catalog().applications.isEmpty());
        dialog->reject();
        QTRY_VERIFY(!desktop.window->findChild<QDialog *>("application_editor"));
        QVERIFY(desktop.service->catalog().applications.isEmpty());
        QVERIFY(desktop.service->files->persisted_saved_paths().isEmpty());

        desktop.trigger("add_application");
        dialog = desktop.window->findChild<QDialog *>("application_editor");
        QVERIFY(dialog);
        QVERIFY(choose_file_with_keyboard(dialog, path));
        target = dialog->findChild<QLineEdit *>("application_path");
        QTRY_VERIFY(!dialog->property("resolve_request_id").isValid());
        QCOMPARE(QDir::cleanPath(target->text()), QDir::cleanPath(path));
        dialog->reject();
        QTRY_VERIFY(!desktop.window->findChild<QDialog *>("application_editor"));

        QSignalSpy preview(desktop.service.get(), &DesktopService::catalog_preview_ready);
        QVERIFY(drop_urls(desktop.window.get(), {QUrl::fromLocalFile(path), QUrl::fromLocalFile(other)},
                          Qt::CopyAction | Qt::MoveAction));
        QTRY_COMPARE(preview.size(), 1);
        QVERIFY(desktop.service->catalog().applications.isEmpty());
    }

    void confirmation_saves_the_application_and_preserves_edited_name() {
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        const auto path = desktop.application_file("test-program");
        QVERIFY(!path.isEmpty());
        desktop.trigger("add_items");
        auto *intake = desktop.window->findChild<QDialog *>("add_items_dialog");
        QVERIFY(intake);
        auto *zone = intake->findChild<QWidget *>("file_drop_zone");
        QVERIFY(zone);
        QVERIFY(drop_urls(zone, {QUrl::fromLocalFile(path)}));
        auto *dialog = desktop.window->findChild<QDialog *>("application_editor");
        QVERIFY(dialog);
        auto *name = dialog->findChild<QLineEdit *>("application_name");
        QVERIFY(name);
        name->setText(QString::fromUtf8("Тестовое приложение"));
        QTRY_VERIFY(!dialog->property("resolve_request_id").isValid());
        QCOMPARE(name->text(), QString::fromUtf8("Тестовое приложение"));
        capture_widget(dialog, "add-application.png");
        QVERIFY(desktop.service->catalog().applications.isEmpty());
        dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
        QTRY_VERIFY(!desktop.window->findChild<QDialog *>("application_editor"));
        QTRY_COMPARE(desktop.service->catalog().applications.size(), 1);
        const auto &record = desktop.service->catalog().applications.first();
        QCOMPARE(record.name, QString::fromUtf8("Тестовое приложение"));
        QCOMPARE(FileManager::saved_path_identity(record.path), FileManager::saved_path_identity(path));

        desktop.service->select(record.id);
        auto *favorite = desktop.window->findChild<QPushButton *>("inspector_favorite");
        QVERIFY(favorite);
        if (!favorite->isVisible()) {
            desktop.trigger("details");
            auto *details = desktop.window->findChild<QDialog *>("details_dialog");
            QVERIFY(details);
            favorite = details->findChild<QPushButton *>("inspector_favorite");
        }
        QVERIFY(favorite && favorite->isVisible());
        auto *motion = favorite->findChild<QVariantAnimation *>();
        QVERIFY(motion);
        desktop.service->settings.setValue("appearance/animations", true);
        emit desktop.service->appearance_changed();
        QSignalSpy motion_states(motion, &QAbstractAnimation::stateChanged);
        favorite->click();
        QTRY_VERIFY(desktop.service->selected() && desktop.service->selected()->favorite);
        if (desktop_platform::animations_enabled()) {
            QVERIFY(std::any_of(motion_states.cbegin(), motion_states.cend(), [](const QList<QVariant> &state) {
                return state.first().value<QAbstractAnimation::State>() == QAbstractAnimation::Running;
            }));
        } else {
            QVERIFY(motion_states.isEmpty());
        }
        QCOMPARE(favorite->accessibleName(), QString("Remove from favorites"));
        capture_widget(favorite->window(), "application-details.png");
    }

    void scenario_check_survives_file_writes_data() {
        QTest::addColumn<QString>("phase");
        QTest::addColumn<bool>("cancel");
        QTest::newRow("write before check is queued") << QString("before") << false;
        QTest::newRow("write while check result is delivered") << QString("result") << false;
        QTest::newRow("stop during write") << QString("result") << true;
        QTest::newRow("step due during write") << QString("step") << false;
        QTest::newRow("stop while step waits for write") << QString("step") << true;
    }

    void scenario_check_survives_file_writes() {
        QFETCH(QString, phase);
        QFETCH(bool, cancel);
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        const auto local_file = desktop.file("notes.txt", "test file");
        app_record program;
        program.name = "Scenario test";
        program.path = desktop.application_file("scenario-check");
        QVERIFY(!local_file.isEmpty() && !program.path.isEmpty());
        QVERIFY(service.save_application(program));
        QTRY_COMPARE(service.catalog().applications.size(), 1);
        const auto app_id = service.catalog().applications.front().id;
        QVERIFY(service.save_scenario({0, "Test scenario", {{app_id, 0, true, {}}}}));
        QTRY_COMPARE(service.catalog().scenarios.size(), 1);
        const auto scenario_id = service.catalog().scenarios.front().id;
        QTRY_VERIFY(!service.saving_catalog());

        bool started_write = false;
        const auto write_file = [&] {
            if (started_write || !service.is_scenario_active())
                return;
            started_write = true;
            if (cancel && phase == "step")
                QTimer::singleShot(0, &service, &DesktopService::cancel_scenario);
            service.files->set_saved(local_file, true);
            QVERIFY(service.profile_busy());
            if (cancel && phase != "step")
                service.cancel_scenario();
        };
        if (phase == "before")
            connect(&service, &DesktopService::scenario_changed, this, write_file);
        else if (phase == "step")
            connect(&service, &DesktopService::scenario_steps_changed, this, [&] {
                if (service.scenario_step_status(0) == "Launching")
                    write_file();
            });
        else
            connect(&service, &DesktopService::scenario_check_changed, this, [&](const qint64 checked) {
                if (checked == scenario_id)
                    write_file();
            });

        service.run_scenario(scenario_id);
        QTRY_VERIFY(started_write && !service.profile_busy());
        QTRY_VERIFY_WITH_TIMEOUT(!service.is_scenario_active(), 1500);
        QVERIFY(service.files->persisted_saved_paths().contains(FileManager::saved_path_identity(local_file)));
        if (cancel) {
            QCOMPARE(service.model.find(app_id)->launch_count, 0);
            if (phase == "step")
                QCOMPARE(service.scenario_step_status(0), QString("Skipped"));
            else
                QVERIFY(service.scenario_run_steps().isEmpty());
        } else {
            QTRY_COMPARE_WITH_TIMEOUT(service.model.find(app_id)->launch_count, 1, 1500);
        }
    }

    void scenario_lists_fit_a_full_row_at_large_text_sizes() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        app_record program;
        program.name = "Study";
        program.path = desktop.application_file("study");
        QVERIFY(!program.path.isEmpty());
        QVERIFY(service.save_application(program));
        QTRY_COMPARE(service.catalog().applications.size(), 1);
        const auto id = service.catalog().applications.front().id;
        QVERIFY(service.save_scenario({0, "Notes", {{id, 250, true, {}}}}));
        QTRY_COMPARE(service.catalog().scenarios.size(), 1);
        QTRY_VERIFY(!service.saving_catalog());
        service.navigate("scenarios");
        auto *page = desktop.window->findChild<QWidget *>("scenarios");
        QVERIFY(page);
        auto *list = page->findChild<QListWidget *>();
        QVERIFY(list && list->currentItem());
        auto *steps = page->findChild<QTreeWidget *>();
        QVERIFY(steps && steps->topLevelItemCount() == 1);
        const auto initial_height = list->visualItemRect(list->currentItem()).height();
        service.settings.setValue("appearance/text_scale", 200);
        emit service.appearance_changed();
        QTRY_VERIFY(list->visualItemRect(list->currentItem()).height() > initial_height);
        for (const auto size : {QSize(960, 640), QSize(1366, 768)}) {
            desktop.window->resize(size);
            QCoreApplication::processEvents();
            const auto row = list->visualItemRect(list->currentItem());
            QVERIFY(row.height() > 0);
            QVERIFY(list->viewport()->height() >= row.height());
            const auto step = steps->visualItemRect(steps->topLevelItem(0));
            QVERIFY(step.height() > 0);
            QVERIFY(steps->viewport()->height() >= step.height());
            for (auto *action : page->findChildren<QPushButton *>())
                if (action->isVisible())
                    QVERIFY(action->width() >= action->minimumSizeHint().width());
        }
    }

    void scenario_icons_follow_the_library_after_loading() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        service.navigate("scenarios");
        QVector<scenario_step> steps;
        const QList<QColor> colors{QColor("#1867d0"), QColor("#d14d72"), QColor("#20aa5b")};
        for (const auto &color : colors) {
            app_record app;
            app.name = "Study " + QString::number(steps.size());
            app.path = desktop.application_file(app.name);
            app.icon_path = desktop.file(app.name + ".png", {});
            QImage image(32, 32, QImage::Format_ARGB32);
            image.fill(color);
            QVERIFY(!app.path.isEmpty() && image.save(app.icon_path));
            QVERIFY(service.save_application(app));
            QTRY_COMPARE(service.catalog().applications.size(), steps.size() + 1);
            QTRY_VERIFY(!service.saving_catalog());
            const auto &records = service.catalog().applications;
            const auto found = std::ranges::find(records, app.name, &app_record::name);
            QVERIFY(found != records.end());
            steps.append({found->id, 0, true, {}});
        }
        QVERIFY(service.save_scenario({0, "Notes", steps}));
        QTRY_COMPARE(service.catalog().scenarios.size(), 1);
        auto *page = desktop.window->findChild<QWidget *>("scenarios");
        QVERIFY(page);
        auto *list = page->findChild<QListWidget *>();
        auto *rows = page->findChild<QTreeWidget *>();
        QVERIFY(list && rows);
        QTRY_COMPARE(list->count(), 1);
        QTRY_COMPARE(rows->topLevelItemCount(), 3);
        const auto color_at = [](const QIcon &icon, int index, int count) {
            const auto image = icon.pixmap(20 * count, 20).toImage();
            return image.isNull() ? QColor{}
                                  : image.pixelColor((2 * index + 1) * image.width() / (2 * count), image.height() / 2);
        };
        for (int i = 0; i < 3; ++i) {
            QTRY_COMPARE(color_at(rows->topLevelItem(i)->icon(0), 0, 1), colors[i]);
            QTRY_COMPARE(color_at(list->item(0)->icon(), i, 3), colors[i]);
        }
    }

    void scenario_removal_keeps_its_target_data() {
        QTest::addColumn<bool>("refresh");
        QTest::newRow("removal pending") << false;
        QTest::newRow("target removed during confirmation") << true;
    }

    void scenario_removal_keeps_its_target() {
        QFETCH(bool, refresh);
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        app_record program;
        program.name = "Scenario test";
        program.path = desktop.application_file("scenario-removal");
        QVERIFY(!program.path.isEmpty());
        QVERIFY(service.save_application(program));
        QTRY_COMPARE(service.catalog().applications.size(), 1);
        const auto app_id = service.catalog().applications.front().id;
        QVERIFY(service.save_scenario({0, "Alpha", {{app_id, 0, true, {}}}}));
        QVERIFY(service.save_scenario({0, "Beta", {{app_id, 0, true, {}}}}));
        QTRY_COMPARE(service.catalog().scenarios.size(), 2);
        QTRY_VERIFY(!service.saving_catalog());
        const auto alpha = service.catalog().scenarios.front().id;
        service.navigate("scenarios");
        const auto buttons = desktop.window->findChildren<QPushButton *>();
        const auto remove = std::ranges::find_if(
            buttons, [](const auto *button) { return button->isVisible() && button->text() == "Remove"; });
        QVERIFY(remove != buttons.end());
        auto *page = desktop.window->findChild<QWidget *>("scenarios");
        QVERIFY(page);
        auto *list = page->findChild<QListWidget *>();
        auto *steps = page->findChild<QTreeWidget *>();
        QVERIFY(list && steps && list->currentItem());
        const auto first = list->visualItemRect(list->currentItem()).center();
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::ControlModifier, first);
        QVERIFY(list->selectedItems().isEmpty());
        QVERIFY(!(*remove)->isEnabled());
        QCOMPARE(steps->topLevelItemCount(), 0);
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, first);
        QVERIFY((*remove)->isEnabled());
        QCOMPARE(steps->topLevelItemCount(), 1);
        QSignalSpy writes(&service, &DesktopService::catalog_write_finished);
        QString prompt;
        QTimer::singleShot(0, *remove, [&] {
            auto *dialog = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            prompt = dialog->text();
            const auto answer = qScopeGuard([dialog] { dialog->button(QMessageBox::Yes)->click(); });
            if (refresh) {
                service.remove_scenario(alpha);
                QTRY_VERIFY(!service.saving_catalog());
            }
        });
        (*remove)->click();
        if (!refresh)
            QVERIFY(!(*remove)->isEnabled());
        QTRY_VERIFY(!service.saving_catalog());
        QCOMPARE(service.catalog().scenarios.size(), 1);
        QCOMPARE(service.catalog().scenarios.front().name, QString("Beta"));
        QCOMPARE(writes.count(), 1);
        QVERIFY((*remove)->isEnabled());
        QVERIFY(prompt.contains("Alpha"));
    }

    void favorites_first_restores_the_prior_sort_data() {
        QTest::addColumn<bool>("restart");
        QTest::newRow("sort menu") << false;
        QTest::newRow("restart with star on") << true;
    }

    void favorites_first_restores_the_prior_sort() {
        QFETCH(bool, restart);
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        const auto sort = [&] { return desktop.window->findChild<QComboBox *>("library_sort"); };
        const auto star = [&] { return desktop.window->findChild<QPushButton *>("favorites_first"); };
        QVERIFY(sort() && star());
        desktop.service->filter.set_sort_mode(3, Qt::DescendingOrder);
        QCOMPARE(sort()->currentIndex(), 3);
        if (restart) {
            star()->click();
            desktop.reopen();
            QTRY_VERIFY(desktop.service->is_ready());
            QVERIFY(sort() && star());
        } else {
            QTest::keyClick(sort(), Qt::Key_Up);
        }
        QCOMPARE(sort()->currentIndex(), 2);
        QVERIFY(star()->isChecked());
        star()->click();
        QCOMPARE(sort()->currentIndex(), 3);
        QCOMPARE(desktop.service->filter.sortOrder(), Qt::DescendingOrder);
        QVERIFY(!star()->isChecked());
    }

    void selecting_all_applications_keeps_a_contiguous_range() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        constexpr int count = 24;
        for (int i = 0; i < count; ++i) {
            app_record record;
            record.name = QString("Editor %1").arg(i);
            record.path = desktop.application_file(QString("editor-%1").arg(i));
            QVERIFY(service.save_application(record));
        }
        auto *list = desktop.window->findChild<QTreeView *>("application_list");
        auto *cards = desktop.window->findChild<QListView *>("application_cards");
        QVERIFY(list && cards);
        QTRY_COMPARE(list->model()->rowCount(), count);
        const auto check = [&](QAbstractItemView *view) {
            QVERIFY(view->isVisible());
            view->clearSelection();
            view->setFocus();
            QTest::keyClick(view, Qt::Key_A, Qt::ControlModifier);
            QCOMPARE(service.selections().size(), count);
            auto *selected = view->selectionModel();
            QCOMPARE(selected->selection().size(), 1);
            QCOMPARE(selected->selectedRows().size(), count);
            const auto first = service.catalog().applications.front();
            QVERIFY(service.set_application_favorite(first.id, !first.favorite));
            QTRY_VERIFY(service.model.find(first.id) && service.model.find(first.id)->favorite != first.favorite);
            QCOMPARE(service.selections().size(), count);
            QCOMPARE(selected->selection().size(), 1);
            view->scrollToTop();
            QTest::mouseClick(view->viewport(), Qt::LeftButton, Qt::ControlModifier,
                              view->visualRect(view->model()->index(0, 0)).center());
            QCOMPARE(service.selections().size(), count - 1);
            QVERIFY(!selected->isRowSelected(0));
            QVERIFY(selected->isRowSelected(count - 1));
        };
        check(list);
        desktop.trigger("library_cards");
        check(cards);
    }

    void application_menu_closes_when_its_selection_changes() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        for (const auto &name : {QString("Alpha"), QString("Beta")}) {
            app_record record;
            record.name = name;
            record.path = desktop.application_file(name);
            QVERIFY(!record.path.isEmpty());
            QVERIFY(service.save_application(record));
        }
        QTRY_COMPARE(service.catalog().applications.size(), 2);
        const auto beta = service.catalog().applications.back().id;
        auto *view = desktop.window->findChild<QTreeView *>("application_list");
        QVERIFY(view && view->isVisible());
        const auto position = view->visualRect(view->model()->index(0, 0)).center();
        QVERIFY(view->viewport()->rect().contains(position));
        bool menu_opened = false;
        bool remained_open = true;
        QTimer::singleShot(0, view, [&] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu)
                return;
            menu_opened = true;
            service.filter.set_query("Beta");
            remained_open = menu->isVisible();
            menu->close();
        });
        emit view->customContextMenuRequested(position);
        QVERIFY(menu_opened);
        QCOMPARE(service.selection(), beta);
        QVERIFY(!remained_open);
    }

    void editing_scenario_preserves_subsecond_delay() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        app_record record;
        record.name = "Program";
        record.path = desktop.application_file("delay-test");
        QVERIFY(!record.path.isEmpty());
        QVERIFY(service.save_application(record));
        QTRY_COMPARE(service.catalog().applications.size(), 1);
        const auto app_id = service.catalog().applications.front().id;
        QVERIFY(service.save_scenario({0, "Original", {{app_id, 1250, true, {}}}}));
        QTRY_COMPARE(service.catalog().scenarios.size(), 1);
        service.navigate("scenarios");
        const auto buttons = desktop.window->findChildren<QPushButton *>();
        const auto edit = std::ranges::find_if(
            buttons, [](const auto *button) { return button->isVisible() && button->text() == "Edit"; });
        QVERIFY(edit != buttons.end());
        (*edit)->click();
        auto *dialog = desktop.window->findChild<QDialog *>("scenario_editor");
        QVERIFY(dialog);
        auto *name = dialog->findChild<QLineEdit *>();
        QVERIFY(name);
        name->setText("Renamed");
        dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save)->click();
        QTRY_COMPARE(service.catalog().scenarios.front().name, QString("Renamed"));
        QCOMPARE(service.catalog().scenarios.front().steps.front().delay_ms, 1250);
    }

    void scenarios_recheck_after_removing_a_saved_file() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        app_record program;
        program.name = "Scenario test";
        program.path = desktop.application_file("scenario-navigation");
        QVERIFY(!program.path.isEmpty());
        QVERIFY(service.save_application(program));
        QTRY_COMPARE(service.catalog().applications.size(), 1);
        const auto app_id = service.catalog().applications.front().id;
        QVERIFY(service.save_scenario({0, "Test scenario", {{app_id, 0, true, {}}}}));
        QTRY_COMPARE(service.catalog().scenarios.size(), 1);
        const auto id = service.catalog().scenarios.front().id;
        const auto path = desktop.file("notes.txt", "test file");
        QVERIFY(!path.isEmpty());
        service.files->set_saved(path, true);
        QTRY_VERIFY(!service.profile_busy());
        service.navigate("files");
        auto *files = desktop.window->findChild<QTreeWidget *>("my_files_list");
        QVERIFY(files);
        QTRY_COMPARE(files->topLevelItemCount(), 1);
        files->setCurrentItem(files->topLevelItem(0));
        const auto buttons = desktop.window->findChildren<QPushButton *>();
        const auto remove = std::ranges::find(buttons, QString("Remove from My files"), &QPushButton::text);
        const auto scenarios = std::ranges::find_if(buttons, [](const auto *button) {
            return button->property("navigation_section").toString() == "scenarios";
        });
        const auto run = std::ranges::find(buttons, QString("Run scenario"), &QPushButton::text);
        QVERIFY(remove != buttons.end() && scenarios != buttons.end() && run != buttons.end());

        (*remove)->click();
        QVERIFY(service.profile_busy());
        (*scenarios)->click();
        QCOMPARE(service.section(), QString("scenarios"));
        QTRY_VERIFY(!service.profile_busy());
        QTRY_VERIFY_WITH_TIMEOUT(service.scenario_checked(id), 1500);
        QVERIFY((*run)->isEnabled());

        service.files->set_saved(path, true);
        QVERIFY(service.profile_busy());
        QVERIFY(!(*run)->isEnabled());
        QTRY_VERIFY(!service.profile_busy());
        QTRY_VERIFY((*run)->isEnabled());
        QCOMPARE(service.model.find(app_id)->launch_count, 0);
    }

    void scenario_steps_ignore_a_deselected_row() {
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        app_record program;
        program.name = "Editor";
        program.path = desktop.application_file("editor");
        QVERIFY(!program.path.isEmpty());
        QVERIFY(desktop.service->save_application(program));
        QTRY_COMPARE(desktop.service->model.rowCount(), 1);
        desktop.trigger("add_scenario");
        auto *dialog = desktop.window->findChild<QDialog *>("scenario_editor");
        QVERIFY(dialog);
        auto *table = dialog->findChild<QTableWidget *>();
        QVERIFY(table);
        const auto control = [dialog](const char *text) -> QPushButton * {
            for (auto *button : dialog->findChildren<QPushButton *>())
                if (button->text() == QCoreApplication::translate("Fora.Deck", text))
                    return button;
            return nullptr;
        };
        auto *add = control("+ Add application");
        auto *remove = control("Remove step");
        auto *up = control("Move up");
        auto *down = control("Move down");
        QVERIFY(add && remove && up && down);
        for (int step = 0; step < 3; ++step)
            add->click();
        QCOMPARE(table->rowCount(), 3);
        auto *second = table->item(1, 0);
        table->selectRow(1);
        table->scrollToItem(second);
        QTRY_VERIFY(second->isSelected() && remove->isEnabled() && up->isEnabled() && down->isEnabled());
        QTest::mouseClick(table->viewport(), Qt::LeftButton, Qt::ControlModifier,
                          table->visualItemRect(second).center());
        QVERIFY(table->selectedItems().isEmpty());
        QCOMPARE(table->currentRow(), 1);
        remove->click();
        QCOMPARE(table->rowCount(), 3);
        QVERIFY(!remove->isEnabled() && !up->isEnabled() && !down->isEnabled());

        table->selectRow(1);
        up->click();
        QCOMPARE(table->currentRow(), 0);
        QVERIFY(!up->isEnabled() && down->isEnabled());
        down->click();
        QCOMPARE(table->currentRow(), 1);
        const auto second_application = table->cellWidget(1, 1)->accessibleName();
        const auto second_delay = table->cellWidget(1, 2)->accessibleName();
        remove->click();
        QCOMPARE(table->rowCount(), 2);
        QCOMPARE(table->cellWidget(1, 1)->accessibleName(), second_application);
        QCOMPARE(table->cellWidget(1, 2)->accessibleName(), second_delay);
        add->click();
        QCOMPARE(table->rowCount(), 3);
        QVERIFY(table->cellWidget(2, 1)->accessibleName() != second_application);
        QVERIFY(table->cellWidget(2, 2)->accessibleName() != second_delay);
    }

    void moving_a_scenario_step_keeps_the_other_editors() {
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        for (int i = 0; i < 2; ++i) {
            app_record program;
            program.name = "Editor";
            program.path = desktop.application_file("editor" + QString::number(i));
            QVERIFY(!program.path.isEmpty());
            QVERIFY(desktop.service->save_application(program));
            QTRY_COMPARE(desktop.service->model.rowCount(), i + 1);
            QTRY_VERIFY(!desktop.service->profile_busy());
        }
        desktop.trigger("add_scenario");
        auto *dialog = desktop.window->findChild<QDialog *>("scenario_editor");
        QVERIFY(dialog);
        auto *table = dialog->findChild<QTableWidget *>();
        QVERIFY(table);
        const auto controls = dialog->findChildren<QPushButton *>();
        const auto add = std::ranges::find(controls, QString("+ Add application"), &QPushButton::text);
        const auto up = std::ranges::find(controls, QString("Move up"), &QPushButton::text);
        QVERIFY(add != controls.end() && up != controls.end());
        (*add)->click();
        (*add)->click();
        const auto choice = [table](int row) { return qobject_cast<QComboBox *>(table->cellWidget(row, 1)); };
        QVERIFY(choice(0) && choice(1));
        QCOMPARE(choice(0)->count(), 2);
        QVERIFY(choice(0)->itemText(0) != choice(0)->itemText(1));
        for (int i = 0; i < choice(0)->count(); ++i) {
            const auto *program = desktop.service->model.find(choice(0)->itemData(i).toLongLong());
            QVERIFY(program);
            QVERIFY(choice(0)->itemText(i).contains(QFileInfo(program->path).fileName()));
            QVERIFY(choice(0)->itemData(i, Qt::ToolTipRole).toString().contains(program->name));
        }
        auto *unchanged = choice(0);
        const auto second_name = choice(1)->accessibleName();
        const auto first = choice(0)->currentData();
        choice(1)->setCurrentIndex(1);
        const auto second = choice(1)->currentData();
        QVERIFY(first != second);
        QVERIFY(!choice(0)->toolTip().isEmpty());
        QCOMPARE(choice(1)->toolTip(), choice(1)->currentData(Qt::ToolTipRole).toString());
        QVERIFY(choice(0)->toolTip() != choice(1)->toolTip());
        QCOMPARE(choice(0)->currentData(), first);
        (*up)->click();
        QCOMPARE(choice(0)->currentData(), second);
        QCOMPARE(choice(1)->currentData(), first);
        QCOMPARE(choice(1), unchanged);
        QCOMPARE(choice(1)->accessibleName(), second_name);
    }

    void scenario_launch_profile_fits_heading_and_selection() {
        QTranslator translator;
        if (qEnvironmentVariableIsSet("FORADECK_TEST_TRANSLATION")) {
            QVERIFY(translator.load(qEnvironmentVariable("FORADECK_TEST_TRANSLATION")));
            qApp->installTranslator(&translator);
        }
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        app_record record;
        record.name = "Editor";
        record.path = desktop.application_file("editor");
        QVERIFY(!record.path.isEmpty());
        desktop.service->save_application(record);
        QTRY_COMPARE(desktop.service->model.rowCount(), 1);
        desktop.trigger("add_scenario");
        auto *dialog = desktop.window->findChild<QDialog *>("scenario_editor");
        QVERIFY(dialog);
        auto *table = dialog->findChild<QTableWidget *>();
        QVERIFY(table);
        for (auto *button : dialog->findChildren<QPushButton *>())
            if (button->text() == QCoreApplication::translate("Fora.Deck", "+ Add application"))
                button->click();
        QCOMPARE(table->rowCount(), 1);
        auto *profiles = qobject_cast<QComboBox *>(table->cellWidget(0, 3));
        QVERIFY(profiles);
        for (const auto size : {dialog->size(), dialog->minimumSize()}) {
            dialog->resize(size);
            QCoreApplication::processEvents();
            capture_widget(dialog, "scenario-" + QString::number(size.width()) + ".png");
            QVERIFY(table->columnWidth(3) >= table->horizontalHeader()->sectionSizeHint(3));
            QVERIFY(profiles->width() >= profiles->sizeHint().width());
            QCOMPARE(profiles->toolTip(), profiles->currentText());
        }
    }

    void favorite_and_default_profile_changes_do_not_overwrite_each_other() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        app_record record;
        record.name = "Firefox";
#ifdef Q_OS_WIN
        record.path = desktop.file("firefox.exe", "browser fixture");
#else
        record.path = desktop.application_file("firefox");
#endif
        QVERIFY(!record.path.isEmpty());
        QVERIFY(service.save_application(record));
        QTRY_COMPARE(service.catalog().applications.size(), 1);
        const auto id = service.catalog().applications.front().id;
        service.select(id);
        auto *favorite = desktop.window->findChild<QPushButton *>("inspector_favorite");
        QVERIFY(favorite && favorite->isEnabled());
        const auto combos = desktop.window->findChildren<QComboBox *>();
        const auto profiles = std::ranges::find_if(
            combos, [](const auto *combo) { return combo->accessibleName() == "Browser launch profile"; });
        QVERIFY(profiles != combos.end());
        QTRY_VERIFY((*profiles)->findData("private") >= 0);
        const auto buttons = desktop.window->findChildren<QPushButton *>();
        const auto make_default = std::ranges::find(buttons, QString("Set as default"), &QPushButton::text);
        QVERIFY(make_default != buttons.end());
        (*profiles)->setCurrentIndex((*profiles)->findData("private"));
        QVERIFY((*make_default)->isEnabled());

        favorite->click();
        (*make_default)->click();
        QTRY_VERIFY(!service.saving_catalog());
        QCOMPARE(service.model.find(id)->default_launch_profile, QString("private"));
        QVERIFY(service.model.find(id)->favorite);

        (*profiles)->setCurrentIndex((*profiles)->findData("normal"));
        QVERIFY((*make_default)->isEnabled());
        (*make_default)->click();
        favorite->click();
        QTRY_VERIFY(!service.saving_catalog());
        QCOMPARE(service.model.find(id)->default_launch_profile, QString("normal"));
        QVERIFY(!service.model.find(id)->favorite);
    }

    void workspace_lists_fit_a_full_row_at_large_text_sizes() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        workspace_item item;
        item.kind = workspace_item_kind::file;
        item.target = desktop.file("note.txt", "note");
        QVERIFY(!item.target.isEmpty());
        QVERIFY(service.save_workspace({0, "Notes", {item}}));
        QTRY_COMPARE(service.catalog().workspaces.size(), 1);
        QTRY_VERIFY(!service.saving_catalog());
        service.settings.setValue("appearance/text_scale", 200);
        emit service.appearance_changed();
        service.navigate("workspaces");
        auto *page = desktop.window->findChild<QWidget *>("workspaces");
        QVERIFY(page);
        for (const auto size : {QSize(960, 640), QSize(1366, 768)}) {
            desktop.window->resize(size);
            QCoreApplication::processEvents();
            int tables = 0;
            for (auto *tree : page->findChildren<QTreeWidget *>()) {
                if (!tree->isVisible())
                    continue;
                QCOMPARE(tree->topLevelItemCount(), 1);
                const auto row = tree->visualItemRect(tree->topLevelItem(0));
                QVERIFY(row.height() > 0);
                QVERIFY(tree->viewport()->height() >= row.height());
                ++tables;
            }
            QCOMPARE(tables, 2);
            for (auto *action : page->findChildren<QPushButton *>())
                if (action->isVisible())
                    QVERIFY(action->width() >= action->minimumSizeHint().width());
            auto *tabs = page->findChild<QTabWidget *>("workspaces_tabs");
            QVERIFY(tabs);
            tabs->tabBar()->setFocus();
            QTRY_VERIFY(tabs->tabBar()->hasFocus());
            tabs->currentWidget()->setFocus(Qt::TabFocusReason);
            QTRY_VERIFY(tabs->currentWidget()->hasFocus());
            QVERIFY(!tabs->currentWidget()->visibleRegion().isEmpty());
        }
        QPushButton *edit = nullptr;
        for (auto *action : page->findChildren<QPushButton *>())
            if (action->text() == "Edit" && action->isVisible())
                edit = action;
        QVERIFY(edit && edit->isEnabled());
        bool opened = false;
        QTimer::singleShot(0, edit, [&] {
            auto *dialog = desktop.window->findChild<QDialog *>("workspace_editor");
            QVERIFY(dialog);
            const auto cleanup = qScopeGuard([dialog] { dialog->reject(); });
            opened = true;
            dialog->setMinimumSize(720, 600);
            dialog->resize(dialog->minimumSize());
            QCoreApplication::processEvents();
            auto *last = dialog->findChild<QPushButton *>("add_browser_set");
            QVERIFY(last);
            auto *buttons = dialog->findChild<QDialogButtonBox *>();
            QVERIFY(buttons);
            QVERIFY(dialog->rect().contains(buttons->geometry()));
            const auto row = [&](const QString &text) {
                for (auto *add : dialog->findChildren<QPushButton *>())
                    if (add->text() == text)
                        return QRect(add->mapTo(dialog, QPoint{}), add->size());
                return QRect{};
            };
            const auto application = row("Application");
            const auto folder = row("Folder");
            QVERIFY(application.isValid() && folder.isValid());
            QVERIFY(application.bottom() < folder.top());
            QVERIFY(folder.bottom() < last->mapTo(dialog, QPoint{}).y());
        });
        edit->click();
        QVERIFY(opened);
    }

    void workspace_actions_ignore_a_deselected_row() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        QVector<workspace_item> items;
        for (int i = 0; i < 3; ++i) {
            workspace_item item;
            item.kind = workspace_item_kind::file;
            item.target = desktop.file(QString::number(i) + ".txt", "note");
            QVERIFY(!item.target.isEmpty());
            items.append(item);
        }
        QVERIFY(service.save_workspace({0, "Notes", items}));
        QTRY_COMPARE(service.catalog().workspaces.size(), 1);
        QTRY_VERIFY(!service.saving_catalog());
        service.navigate("workspaces");
        const auto control = [](QWidget *parent, const QString &name) -> QPushButton * {
            for (auto *button : parent->findChildren<QPushButton *>())
                if (button->isVisible() && (button->text() == name || button->accessibleName() == name))
                    return button;
            return nullptr;
        };
        auto *edit = control(desktop.window.get(), "Edit");
        QVERIFY(edit && edit->isEnabled());
        bool opened = false;
        QTimer::singleShot(0, edit, [&] {
            auto *dialog = desktop.window->findChild<QDialog *>("workspace_editor");
            QVERIFY(dialog);
            const auto cleanup = qScopeGuard([dialog] { dialog->reject(); });
            opened = true;
            auto *list = dialog->findChild<QTreeWidget *>();
            auto *remove = control(dialog, "Remove");
            auto *up = control(dialog, "Move up");
            auto *down = control(dialog, "Move down");
            auto *change = control(dialog, "Edit");
            QVERIFY(list && remove && up && down && change);
            QCOMPARE(list->topLevelItemCount(), 3);
            auto *second = list->topLevelItem(1);
            list->setCurrentItem(second);
            list->scrollToItem(second);
            QTRY_VERIFY(second->isSelected() && remove->isEnabled() && up->isEnabled() && down->isEnabled());
            QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::ControlModifier,
                              list->visualItemRect(second).center());
            QVERIFY(list->selectedItems().isEmpty());
            remove->click();
            QCOMPARE(list->topLevelItemCount(), 3);
            QVERIFY(!remove->isEnabled() && !change->isEnabled() && !up->isEnabled() && !down->isEnabled());
            list->setCurrentItem(list->topLevelItem(0));
            remove->click();
            QCOMPARE(list->topLevelItemCount(), 2);
        });
        edit->click();
        QVERIFY(opened);
        QCOMPARE(service.catalog().workspaces.front().items.size(), 3);
        auto *page = desktop.window->findChild<QWidget *>("workspaces");
        QVERIFY(page);
        QTreeWidget *list = nullptr;
        for (auto *tree : page->findChildren<QTreeWidget *>())
            if (tree->isVisible() && tree->topLevelItemCount() == 1 && tree->topLevelItem(0)->text(0) == "Notes")
                list = tree;
        QVERIFY(list);
        auto *duplicate = control(page, "Duplicate");
        auto *remove = control(page, "Delete");
        auto *run = control(page, "Run workspace");
        QVERIFY(duplicate && remove && run);
        auto *first = list->topLevelItem(0);
        QTRY_VERIFY(first->isSelected() && edit->isEnabled());
        const auto position = list->visualItemRect(first).center();
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::ControlModifier, position);
        QVERIFY(list->selectedItems().isEmpty());
        QVERIFY(!edit->isEnabled() && !duplicate->isEnabled() && !remove->isEnabled() && !run->isEnabled());
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, position);
        QVERIFY(edit->isEnabled() && duplicate->isEnabled() && remove->isEnabled() && run->isEnabled());
    }

    void workspace_launch_survives_file_writes() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        const auto local_file = desktop.file("notes.txt", "test file");
        app_record program;
        program.name = "Workspace test";
        program.path = desktop.application_file("workspace-check");
        QVERIFY(!local_file.isEmpty() && !program.path.isEmpty());
        QVERIFY(service.save_application(program));
        QTRY_COMPARE(service.catalog().applications.size(), 1);
        workspace_item item;
        item.application_id = service.catalog().applications.front().id;
        QVERIFY(service.save_workspace({0, "Test workspace", {item}}));
        QTRY_COMPARE(service.catalog().workspaces.size(), 1);
        QTRY_VERIFY(!service.saving_catalog());

        auto &runs = service.workspace_runs();
        bool started_write = false;
        connect(&runs, &WorkspaceCoordinator::changed, this, [&] {
            if (started_write || runs.report().isEmpty() ||
                runs.report().front().state != workspace_step_state::launching)
                return;
            started_write = true;
            service.files->set_saved(local_file, true);
            QVERIFY(service.profile_busy());
        });
        QVERIFY(service.prepare_workspace(service.catalog().workspaces.front().id));
        QTRY_VERIFY(started_write && !runs.active() && !service.profile_busy());
        QVERIFY(service.files->persisted_saved_paths().contains(FileManager::saved_path_identity(local_file)));
        QCOMPARE(runs.report().size(), 1);
        QVERIFY2(runs.report().front().opened, qPrintable(runs.report().front().detail));
        QTRY_COMPARE(service.model.find(item.application_id)->launch_count, 1);
    }

    void empty_workspace_search_opens_editor() {
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        QVERIFY(desktop.service->catalog().applications.isEmpty());
        QVERIFY(desktop.service->catalog().workspaces.isEmpty());
        desktop.window->show_overlay();
        QWidget *overlay = nullptr;
        for (auto *widget : QApplication::topLevelWidgets())
            if (widget->objectName() == "search_overlay" && widget->isVisible())
                overlay = widget;
        QVERIFY(overlay);
        auto *input = overlay->findChild<QLineEdit *>("overlay_search_input");
        auto *results = overlay->findChild<SearchResults *>();
        QVERIFY(input && results);
        input->setText("@");
        QCOMPARE(results->result_count(), 1);
        QCOMPARE(results->currentIndex().data().toString(), "New workspace");
        bool opened = false;
        QTimer::singleShot(0, desktop.window.get(), [&] {
            if (auto *editor = desktop.window->findChild<QDialog *>("workspace_editor")) {
                opened = true;
                editor->reject();
            }
        });
        QTest::keyClick(input, Qt::Key_Return);
        QVERIFY(opened);
        QCOMPARE(desktop.service->section(), "workspaces");
        QVERIFY(!desktop.service->workspace_runs().active());
        QVERIFY(desktop.service->catalog().workspaces.isEmpty());
    }

    void window_layout_presets_keep_numbers_optional() {
        QTranslator translator;
        if (qEnvironmentVariableIsSet("FORADECK_TEST_TRANSLATION")) {
            QVERIFY(translator.load(qEnvironmentVariable("FORADECK_TEST_TRANSLATION")));
            qApp->installTranslator(&translator);
        }
        workspace_desktop screens{
            true,
            true,
            {},
            {{"native-screen-a", {0, 0, 1200, 900}, true}, {"native-screen-b", {-1600, 0, 1600, 900}, false}},
            {}};
        auto coordinator = std::make_unique<WorkspaceCoordinator>(
            std::make_unique<FakeBackend>(screens), [](const auto &...) { return 0; },
            [](const auto &) { return false; });
        TestDesktop desktop(std::move(coordinator));
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        service.navigate("workspaces");
        service.workspace_runs().check_capabilities();
        QTRY_VERIFY(service.workspace_runs().desktop().can_place);
        bool reviewed = false;
        QTimer::singleShot(0, this, [&] {
            auto *workspace = desktop.window->findChild<QDialog *>("workspace_editor");
            QVERIFY(workspace);
            const auto cleanup = qScopeGuard([&] { workspace->reject(); });
            auto *add = workspace->findChild<QPushButton *>("add_browser_set");
            QVERIFY(add);
            QTimer::singleShot(0, this, [&] {
                auto *editor = desktop.window->findChild<QDialog *>("browser_set_editor");
                QVERIFY(editor);
                const auto dismiss = qScopeGuard([&] { editor->reject(); });
                auto *placement = editor->findChild<QGroupBox *>("workspace_placement");
                auto *preset = editor->findChild<QComboBox *>("workspace_layout_choice");
                QVERIFY(placement && preset);
                QVERIFY(!placement->isChecked() && !preset->isVisible());
                placement->setChecked(true);
                QVERIFY(preset->isVisible());
                const auto values = placement->findChildren<QDoubleSpinBox *>();
                QCOMPARE(values.size(), 4);
                for (auto *spin : values)
                    QVERIFY(!spin->isVisible());
                auto *screen = placement->findChild<QComboBox *>();
                QVERIFY(screen && screen != preset);
                screen->setCurrentIndex(2);
                QVERIFY(!screen->currentText().contains("native-screen"));
                QCOMPARE(screen->currentText(), QCoreApplication::translate("Workspaces", "Left screen"));
                preset->setCurrentIndex(1);
                QCOMPARE(preset->currentData().toRectF(), QRectF(0, 0, 0.5, 1));
                QCoreApplication::processEvents();
                editor->findChild<QScrollArea *>()->ensureWidgetVisible(placement);
                capture_widget(editor, "simple-placement.png");
                preset->setCurrentIndex(preset->count() - 1);
                for (auto *spin : values)
                    QVERIFY(spin->isVisible());
                preset->setCurrentIndex(3);
                QVERIFY(preset->currentData(Qt::UserRole + 1).toBool());
                for (auto *spin : values)
                    QVERIFY(!spin->isVisible());
                reviewed = true;
            });
            add->click();
        });
        emit service.workspace_creation_requested();
        QVERIFY(reviewed);
    }

    void workspace_browser_report_data() {
        QTest::addColumn<bool>("quick");
        QTest::addColumn<bool>("warm");
        QTest::newRow("main-cold") << false << false;
        QTest::newRow("quick-cold") << true << false;
        QTest::newRow("main-warm") << false << true;
        QTest::newRow("quick-warm") << true << true;
        QTest::newRow("quick-warm-locked") << true << true;
    }

    void workspace_browser_report() {
        QFETCH(bool, quick);
        QFETCH(bool, warm);
        const auto locked = QByteArray(QTest::currentDataTag()) == "quick-warm-locked";
        QTranslator translator;
        if (qEnvironmentVariableIsSet("FORADECK_TEST_TRANSLATION")) {
            QVERIFY(translator.load(qEnvironmentVariable("FORADECK_TEST_TRANSLATION")));
            qApp->installTranslator(&translator);
        }
        QTemporaryDir profiles;
        QVERIFY(profiles.isValid());
#ifdef Q_OS_WIN
        constexpr auto variable = "LOCALAPPDATA";
        const QString root = profiles.filePath("Google/Chrome/User Data");
#else
        constexpr auto variable = "XDG_CONFIG_HOME";
        const QString root = profiles.filePath("google-chrome");
#endif
        const auto previous = qgetenv(variable);
        QVERIFY(qputenv(variable, QFile::encodeName(profiles.path())));
        const auto restore =
            qScopeGuard([&] { previous.isNull() ? qunsetenv(variable) : qputenv(variable, previous); });
        const auto write = [&](const QString &file, const QByteArray &data) {
            QFile out(root + '/' + file);
            return out.open(QIODevice::WriteOnly) && out.write(data) == data.size();
        };
        QVERIFY(QDir().mkpath(root + "/Default/Sessions"));
        QVERIFY(write("Local State", R"({"profile":{"info_cache":{"Default":{}}}})"));
        const auto old_window = chromium_window_fixture(1, 10, {"https://example.org/a"});
        if (!locked)
            QVERIFY(write("Default/Sessions/Session_100", old_window));
        auto backend = std::make_unique<FakeBackend>(workspace_desktop{
            true, true, {}, {{"main", {0, 0, 1200, 900}, true}, {"side", {-1920, 30, 1920, 1000}, false}}, {}});
        auto *controlled = backend.get();
        int launches = 0;
        auto coordinator = std::make_unique<WorkspaceCoordinator>(
            std::move(backend),
            [&](const auto &, const auto &, bool, quint64, const auto &, const auto &) { return ++launches; },
            [](const auto &) { return false; });
        TestDesktop desktop(std::move(coordinator));
        QTRY_VERIFY(desktop.service->is_ready());
        // The second shortcut targets a regular session. The first-run tour is modal.
        desktop.service->complete_first_run();
        desktop.service->complete_onboarding();
        QTRY_VERIFY(!desktop.service->saving_catalog());
        app_record browser;
#ifdef Q_OS_WIN
        browser.path = desktop.file("chrome.exe", "browser fixture");
#else
        browser.path = desktop.application_file("google-chrome");
#endif
        browser.name = "Chrome";
        QVERIFY(!browser.path.isEmpty());
        desktop.service->save_application(browser);
        QTRY_COMPARE(desktop.service->catalog().applications.size(), 1);
        workspace_item item;
        item.application_id = desktop.service->catalog().applications.front().id;
        item.reuse_existing = false;
        item.browser_set =
            workspace_browser_set{false, {"https://example.org/a", "https://example.org/b", "https://example.org/c"}};
        item.placement = workspace_placement{"side", {0, 0, 0.5, 1}};
        desktop.service->save_workspace({0, "Study", {item}});
        QTRY_COMPARE(desktop.service->catalog().workspaces.size(), 1);
        workspace_window old{1, 42, 44, browser.path, "Study", {80, 90, 800, 600}};
        auto added = old;
        added.handle = 2;
        if (locked)
            added.title = "New tutorial page";
        if (warm)
            controlled->windows({old});
        auto &runs = desktop.service->workspace_runs();
        bool reviewed = false;
        bool themed = false, restored = false;
        auto *presentation = desktop.service->findChild<PluginPresentation *>();
        if (quick && warm) {
            QVERIFY(presentation);
            const QJsonObject palette{{"background", "#1c1526"},
                                      {"surface", "#2d223a"},
                                      {"text", "#f3ecfa"},
                                      {"accent", "#bc94eb"},
                                      {"accentText", "#251535"}};
            const QJsonObject surfaces{{"popups", QJsonObject{{"palette", palette}}}};
            QVERIFY(
                presentation->publish("custom", "ui.themes.publish", {{"theme", QJsonObject{{"surfaces", surfaces}}}})
                    .contains("result"));
            desktop.service->settings.setValue("appearance/plugin_theme", "custom");
            emit desktop.service->appearance_changed();
        }
        QTimer prompt;
        connect(&prompt, &QTimer::timeout, &prompt, [&] {
            auto *dialog = desktop.window->findChild<QDialog *>("workspace_preflight");
            if (!dialog || !dialog->isVisible())
                return;
            prompt.stop();
            auto *choice = dialog->findChild<QComboBox *>("workspace_target");
            reviewed = choice && choice->currentData().toInt() == 1;
            capture_widget(dialog, quick ? "workspace-preflight-themed.png" : "workspace-preflight.png");
            if (quick && warm) {
                themed = dialog->property("foradeckPluginCaptionColor").value<QColor>() == QColor("#1c1526");
                presentation->remove("custom");
                restored = !dialog->property("foradeckPluginCaptionColor").isValid();
            }
            dialog->accept();
        });
        prompt.start(30);
        if (quick) {
            desktop.window->show_overlay();
            QWidget *overlay = nullptr;
            for (auto *widget : QApplication::topLevelWidgets())
                if (widget->objectName() == "search_overlay" && widget->isVisible())
                    overlay = widget;
            QVERIFY(overlay);
            auto *input = overlay->findChild<QLineEdit *>("overlay_search_input");
            QVERIFY(input);
            input->setText("@study");
            QTest::keyClick(input, Qt::Key_Return);
        } else {
            desktop.service->navigate("workspaces");
            auto *run = desktop.window->findChild<QPushButton *>("workspace_run");
            QVERIFY(run && run->isEnabled());
            run->click();
        }
        QTRY_COMPARE(launches, 1);
        QCOMPARE(reviewed, warm);
        if (quick && warm)
            QVERIFY(themed && restored);
        QCOMPARE(runs.workspace_id(), desktop.service->catalog().workspaces.front().id);
        controlled->windows(warm ? QVector<workspace_window>{added, old} : QVector<workspace_window>{added});
        runs.launch_finished({1, "workspace_launch", operation_state::completed, {}}, warm ? 43 : added.pid);
        if (locked) {
            QTRY_COMPARE(runs.outcome(), workspace_outcome::partial);
            auto *place = desktop.window->findChild<QPushButton *>("workspace_review_placement");
            QVERIFY(place && place->isVisible() && place->isEnabled());
            bool previewed = false;
            QTimer approve;
            connect(&approve, &QTimer::timeout, &approve, [&] {
                auto *box = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
                if (!box)
                    return;
                approve.stop();
                previewed = box->text().contains(added.title) &&
                            box->text().contains(QCoreApplication::translate("Workspaces", "Left screen")) &&
                            !box->text().contains("PID") && !box->text().contains("-1920") &&
                            box->defaultButton() == box->button(QMessageBox::Cancel);
                capture_widget(box, "workspace-review-placement.png");
                box->button(QMessageBox::Yes)->click();
            });
            approve.start(20);
            QTest::keyClick(place, Qt::Key_Space);
            QTRY_VERIFY(runs.report().front().placement_verified);
            QVERIFY(previewed);
            QCOMPARE(launches, 1);
            QCOMPARE(runs.outcome(), workspace_outcome::partial);
            QVERIFY(runs.report().front().browser_tabs_unconfirmed);
            QCOMPARE(controlled->snapshot().windows.front().frame, QRect(-1920, 30, 960, 1000));
            QCOMPARE(controlled->snapshot().windows.back().frame, old.frame);
            QVERIFY(!place->isVisible());
            return;
        }
        QTRY_VERIFY(runs.report().front().checking_tabs);
        QVERIFY(runs.report().front().opened);
        QCOMPARE(runs.report().front().placement_verified, !warm);
        QCOMPARE(runs.outcome(), workspace_outcome::none);
        auto *bar = desktop.window->findChild<QProgressBar *>("workspace_progress");
        auto *status = desktop.window->findChild<QLabel *>("workspace_progress_status");
        auto *tabs = desktop.window->findChild<QTabWidget *>("workspaces_tabs");
        QVERIFY(bar && status && tabs && tabs->currentWidget());
        auto *report = tabs->currentWidget()->findChild<QTreeWidget *>();
        QVERIFY(report && report->isVisible());
        QCOMPARE(bar->value(), 0);
        QCOMPARE(status->text(), QCoreApplication::translate("Workspaces", "Checking tabs"));
        const auto save = [&](const QByteArray &last) {
            const auto links = chromium_window_fixture(2, 20, {"https://example.org/a", "https://example.org/b", last});
            return write(warm ? "Default/Sessions/Session_100" : "Default/Sessions/Session_200",
                         warm ? old_window + links.mid(8) : links);
        };
        QVERIFY(save("https://example.org/redirect"));
        QTRY_COMPARE(runs.report().front().confirmed_tabs, 2);
        QVERIFY(report->topLevelItem(0)->text(1).contains("2/3"));
        QCOMPARE(bar->value(), 0);
        QCOMPARE(runs.report().front().placement_verified, !warm);
        auto *cancel = desktop.window->findChild<QPushButton *>("workspace_cancel");
        auto *details = desktop.window->findChild<QLabel *>("workspace_step_details");
        QVERIFY(cancel && cancel->isVisible() && cancel->isEnabled() && details);
        if (quick) {
            const auto generation = runs.run_id();
            desktop.window->show_overlay();
            QWidget *overlay = nullptr;
            for (auto *widget : QApplication::topLevelWidgets())
                if (widget->objectName() == "search_overlay" && widget->isVisible())
                    overlay = widget;
            QVERIFY(overlay);
            auto *input = overlay->findChild<QLineEdit *>("overlay_search_input");
            QVERIFY(input);
            input->setText("@study");
            QTest::keyClick(input, Qt::Key_Return);
            QVERIFY(!overlay->isVisible());
            QCOMPARE(runs.run_id(), generation);
            QCOMPARE(launches, 1);
        }
        capture_widget(desktop.window.get(), warm ? "workspace-warm-pending.png" : "workspace-cold-pending.png");
        QVERIFY(save("https://example.org/c"));
        QTRY_COMPARE(runs.outcome(), workspace_outcome::completed);
        QCOMPARE(launches, 1);
        QCOMPARE(runs.report().front().confirmed_tabs, 3);
        QVERIFY(runs.report().front().placement_verified);
        QVERIFY(report->topLevelItem(0)->text(1).contains("3/3"));
        QCOMPARE(bar->value(), 1);
        QCOMPARE(status->text(), QCoreApplication::translate("Workspaces", "Workspace run finished"));
        QVERIFY(!cancel->isVisible());
        QCOMPARE(controlled->snapshot().windows.first().frame, QRect(-1920, 30, 960, 1000));
        if (warm)
            QCOMPARE(controlled->snapshot().windows.back().frame, old.frame);
        capture_widget(desktop.window.get(), warm ? "workspace-warm-ready.png" : "workspace-cold-ready.png");
    }

    void quick_search_runs_selected_workspace() {
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        workspace_item link;
        link.kind = workspace_item_kind::url;
        link.target = "https://example.org/";
        link.enabled = false;
        desktop.service->save_workspace({0, "Fora.Deck", {link}});
        desktop.service->save_workspace({0, "Research", {link}});
        QTRY_COMPARE(desktop.service->catalog().workspaces.size(), 2);
        desktop.window->show_overlay();
        auto *overlay = desktop.window->findChild<QWidget *>("search_overlay");
        if (!overlay)
            for (auto *widget : QApplication::topLevelWidgets())
                if (widget->objectName() == "search_overlay")
                    overlay = widget;
        QVERIFY(overlay);
        auto *input = overlay->findChild<QLineEdit *>("overlay_search_input");
        auto *results = overlay->findChild<SearchResults *>();
        QVERIFY(input && results);
        input->setText("@");
        QCOMPARE(results->result_count(), 2);
        QTest::keyClick(input, Qt::Key_Down);
        QCOMPARE(results->currentIndex().data().toString(), QString("Research"));
        emit desktop.service->appearance_changed();
        QCOMPARE(results->currentIndex().data().toString(), QString("Research"));
        input->setText("@unmatched workspace");
        QCOMPARE(results->result_count(), 0);
        input->setText("@fora");
        QCOMPARE(results->result_count(), 1);
        QCOMPARE(results->model()->index(0, 0).data().toString(), QString("Fora.Deck"));
        capture_widget(overlay, "workspace-search.png");
        QTest::keyClick(input, Qt::Key_Return);
        QTRY_COMPARE(desktop.service->workspace_runs().name(), QString("Fora.Deck"));
        QCOMPARE(desktop.service->section(), QString("workspaces"));
        QTRY_VERIFY(!overlay->isVisible());
        auto *bar = desktop.window->findChild<QProgressBar *>("workspace_progress");
        auto *count = desktop.window->findChild<QLabel *>("workspace_progress_count");
        auto *status = desktop.window->findChild<QLabel *>("workspace_progress_status");
        QVERIFY(bar && count && status);
        QTRY_VERIFY(bar->isVisible());
        QCOMPARE(bar->height(), 8);
        QVERIFY(!bar->isTextVisible());
        QTRY_COMPARE(bar->value(), 1);
        QCOMPARE(bar->maximum(), 1);
        QCOMPARE(count->text(), QString("1 / 1 steps processed"));
        QTRY_COMPARE(status->text(), QString("Workspace failed"));
        QCOMPARE(bar->accessibleDescription(), status->text());
        capture_widget(desktop.window.get(), "workspace-launch-report.png");

        auto *tabs = desktop.window->findChild<QTabWidget *>("workspaces_tabs");
        QVERIFY(tabs && tabs->currentWidget());
        auto *report = tabs->currentWidget()->findChild<QTreeWidget *>();
        QVERIFY(report && report->isVisible());
        auto *header = report->header();
        QCOMPARE(header->count(), 3);
        for (const int width : {960, 2048}) {
            desktop.window->resize(width, 800);
            QCoreApplication::processEvents();
            QTRY_COMPARE(header->length(), report->viewport()->width());
            QVERIFY(header->sectionSize(0) < header->sectionSize(1));
            QVERIFY(header->sectionSize(1) < header->sectionSize(2));
        }
        auto *handle = header->viewport();
        for (const int column : {2, 0, 1}) {
            const int before = header->sectionSize(column);
            const QPoint edge(header->sectionViewportPosition(column) + before - 1, handle->height() / 2);
            const QPoint target = edge - QPoint(24, 0);
            QTest::mousePress(handle, Qt::LeftButton, Qt::NoModifier, edge);
            QTest::mouseMove(handle, target);
            QTest::mouseRelease(handle, Qt::LeftButton, Qt::NoModifier, target);
            QTRY_VERIFY(header->sectionSize(column) < before);
        }
        const int manual_width = header->length();
        capture_widget(report, "workspace-launch-resized.png");
        desktop.window->resize(1280, 800);
        QCoreApplication::processEvents();
        QCOMPARE(header->length(), manual_width);
    }

#ifdef Q_OS_LINUX
    void workspace_browser_editor_rejects_conflicting_desktop_exec_data() {
        QTest::addColumn<QByteArray>("arguments");
        QTest::addColumn<bool>("available");
        QTest::newRow("normal") << QByteArray(" %U") << true;
        QTest::newRow("private-default") << QByteArray(" --incognito %U") << false;
    }

    void workspace_browser_editor_rejects_conflicting_desktop_exec() {
        QFETCH(QByteArray, arguments);
        QFETCH(bool, available);
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        const auto executable = desktop.application_file("google-chrome");
        QVERIFY(!executable.isEmpty());

        app_record browser;
        browser.name = "Chrome with private default";
        browser.path =
            desktop.file("google-chrome.desktop", "[Desktop Entry]\nType=Application\nName=Chrome\nExec=\"" +
                                                      QFile::encodeName(executable) + '"' + arguments + '\n');
        browser.target_kind = "desktop";
        QVERIFY(!browser.path.isEmpty());
        QVERIFY(desktop.service->save_application(browser));
        QTRY_COMPARE(desktop.service->catalog().applications.size(), 1);
        const auto &saved = desktop.service->catalog().applications.front();
        QCOMPARE(Application::browser_family(saved), QString("chrome"));
        QVERIFY(saved.arguments.isEmpty());

        desktop.service->navigate("workspaces");
        auto *page = desktop.window->findChild<QWidget *>("workspaces");
        QVERIFY(page);
        const auto buttons = page->findChildren<QPushButton *>();
        const auto create = std::ranges::find(buttons, QString("New workspace"), &QPushButton::text);
        QVERIFY(create != buttons.end());
        std::optional<bool> enabled;
        QTimer::singleShot(0, this, [&] {
            auto *workspace = desktop.window->findChild<QDialog *>("workspace_editor");
            QVERIFY(workspace);
            auto *add_set = workspace->findChild<QPushButton *>("add_browser_set");
            QVERIFY(add_set);
            QTimer::singleShot(0, this, [&] {
                auto *editor = workspace->findChild<QDialog *>("browser_set_editor");
                QVERIFY(editor);
                const auto cleanup = qScopeGuard([editor] { editor->reject(); });
                auto *urls = editor->findChild<QPlainTextEdit *>("browser_set_urls");
                auto *actions = editor->findChild<QDialogButtonBox *>();
                QVERIFY(urls && actions);
                urls->setPlainText("https://example.org/page");
                for (auto *button : actions->buttons())
                    if (actions->buttonRole(button) == QDialogButtonBox::AcceptRole)
                        enabled = button->isEnabled();
            });
            add_set->click();
            workspace->reject();
        });
        (*create)->click();
        QVERIFY(enabled.has_value());
        QCOMPARE(*enabled, available);
    }
#endif

#ifdef FORADECK_ENABLE_BROWSER_EXTENSION
    void capture_tree_saves_checked_browser_tabs() {
        QTemporaryDir profiles;
        QVERIFY(profiles.isValid());
#ifdef Q_OS_WIN
        constexpr auto variable = "APPDATA";
#else
        constexpr auto variable = "HOME";
#endif
        const auto previous = qgetenv(variable);
        QVERIFY(qputenv(variable, QFile::encodeName(profiles.path())));
        const auto restore_environment =
            qScopeGuard([&] { previous.isNull() ? qunsetenv(variable) : qputenv(variable, previous); });
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        app_record browser;
#ifdef Q_OS_WIN
        browser.path = desktop.file("firefox.exe", "browser fixture");
#else
        browser.path = desktop.application_file("firefox");
#endif
        browser.name = "Firefox";
        browser.default_launch_profile = "profile:Preferred";
        QVERIFY(!browser.path.isEmpty());
        desktop.service->save_application(browser);
        QTRY_COMPARE(desktop.service->catalog().applications.size(), 1);
        workspace_item item;
        item.application_id = desktop.service->catalog().applications.front().id;
        item.display_name = browser.name;
        item.placement = workspace_placement{"primary", {0, 0, 0.5, 0.5}, false};
        workspace_capture_candidate candidate;
        candidate.window.executable = browser.path;
        candidate.window.title = "First — Reference — Mozilla Firefox";
        candidate.item = item;
        ui_context context;
        context.settings = &desktop.service->settings;
        QProcess host;
        QByteArray frames;
        const auto send = [&](const QJsonObject &object) {
            const auto bytes = QJsonDocument(object).toJson(QJsonDocument::Compact);
            const auto size = static_cast<quint32>(bytes.size());
            host.write(reinterpret_cast<const char *>(&size), sizeof(size));
            host.write(bytes);
        };
        connect(&host, &QProcess::readyReadStandardOutput, this, [&] {
            frames += host.readAllStandardOutput();
            quint32 size = 0;
            if (frames.size() < static_cast<qsizetype>(sizeof(size)))
                return;
            std::memcpy(&size, frames.constData(), sizeof(size));
            if (frames.size() < static_cast<qsizetype>(sizeof(size) + size))
                return;
            const auto request = QJsonDocument::fromJson(frames.mid(sizeof(size), size)).object();
            frames.remove(0, sizeof(size) + size);
            QCOMPARE(request.value("op").toString(), QString("capture"));
            const QColor favicon_color("#0ca67f");
            QImage favicon(16, 16, QImage::Format_ARGB32);
            favicon.fill(favicon_color);
            QByteArray png;
            QBuffer image_buffer(&png);
            QVERIFY(image_buffer.open(QIODevice::WriteOnly) && favicon.save(&image_buffer, "PNG"));
            const QJsonArray favicons{QStringLiteral("data:image/png;base64,") + QString::fromLatin1(png.toBase64())};
            const QJsonArray tabs{QJsonObject{{"title", "First"},
                                              {"url", "https://example.org/first"},
                                              { "favicon",
                                                0 }},
                                  QJsonObject{{"title", "Second"},
                                              { "url",
                                                "https://example.org/second" }},
                                  QJsonObject {
                                      {"title", "Local file"},
                                      { "url",
                                        "file:///local" }
                                  }};
            const QJsonArray windows{QJsonObject{{"active_title", "First — Reference"},
                                                 {"window_id", 12},
                                                 { "tabs",
                                                   tabs }},
                                     QJsonObject {
                                         {"active_title", "First"},
                                         { "tabs",
                                           QJsonArray {
                                               QJsonObject {
                                                   {"title", "Elsewhere"},
                                                   { "url",
                                                     "https://example.org/unrelated" }
                                               }
                                           } }
                                     }};
            send({{"op", "capture_snapshot"},
                  {"version", 1},
                  {"browser", "firefox"},
                  {"code", request.value("code")},
                  {"favicons", favicons},
                  { "windows",
                    windows }});
        });
        QTimer timeout;
        timeout.setSingleShot(true);
        connect(&timeout, &QTimer::timeout, this, [&] {
            if (auto *editor = desktop.window->findChild<QDialog *>("workspace_editor"))
                editor->reject();
            if (auto *capture = desktop.window->findChild<QDialog *>("workspace_capture_preview"))
                capture->reject();
        });
        timeout.start(10000);
        QTimer::singleShot(0, this, [&] {
            auto *capture = desktop.window->findChild<QDialog *>("workspace_capture_preview");
            QVERIFY(capture);
            auto *tree = capture->findChild<QTreeWidget *>("workspace_capture_tree");
            auto *next = capture->findChild<QPushButton *>("workspace_capture_continue");
            auto *summary = capture->findChild<QLabel *>("workspace_capture_summary");
            QVERIFY(tree && next && summary);
            QVERIFY(!capture->findChild<QPushButton *>("capture_window_tabs"));
            QTRY_VERIFY(capture->findChild<QPushButton *>("connect_capture_browser"));
            host.start(browser_host_program(host), {"manifest.json", browser_import::firefox_id});
            QVERIFY2(host.waitForStarted(), qPrintable(host.errorString()));
            send({{"op", "subscribe_capture"}, {"version", 1}, { "browser", "firefox" }});
            auto *root = tree->topLevelItem(0);
            QVERIFY(root);
            auto *source = capture->findChild<QComboBox *>("workspace_capture_browser_window");
            QVERIFY(source);
            QTRY_COMPARE_WITH_TIMEOUT(source->count(), 3, 5000);
            QCOMPARE(source->currentIndex(), 0);
            QVERIFY(source->itemText(1).contains("First — Reference"));
            QVERIFY(source->itemText(1).contains("Unknown profile"));
            QVERIFY(source->itemText(1).contains("Browser window 12"));
            source->setCurrentIndex(1);
            QCOMPARE(root->child(0)->data(0, Qt::UserRole).toString(), QString("https://example.org/first"));
            QCOMPARE(root->childCount(), 3);
            QCOMPARE(root->child(0)->text(0), QString("First"));
            QCOMPARE(root->child(1)->text(0), QString("Second"));
            QTRY_COMPARE(root->child(0)->icon(0).pixmap(16, 16).toImage().pixelColor(8, 8), QColor("#0ca67f"));
            QVERIFY(!root->child(1)->icon(0).isNull());
            QVERIFY(root->isExpanded());
            root->child(0)->setCheckState(0, Qt::Unchecked);
            QCOMPARE(summary->text(), QString("Windows: 1 · Tabs: 1"));
            root->setCheckState(0, Qt::Unchecked);
            QVERIFY(root->child(1)->isDisabled());
            root->setCheckState(0, Qt::Checked);
            QCOMPARE(root->child(0)->checkState(0), Qt::Unchecked);
            QCOMPARE(root->child(1)->checkState(0), Qt::Checked);
            const auto chosen = source->currentData();
            QLocalSocket late;
            late.connectToServer(browser_import::capture_server_name());
            QVERIFY(late.waitForConnected());
            const auto send_late = [&](const QJsonObject &message) {
                late.write(QJsonDocument(message).toJson(QJsonDocument::Compact) + '\n');
            };
            send_late({{"op", "subscribe_capture"}, {"version", 1}, { "browser", "firefox" }});
            QTRY_VERIFY(late.canReadLine());
            const auto request = QJsonDocument::fromJson(late.readLine()).object();
            QCOMPARE(request.value("op").toString(), QString("capture"));
            const QJsonArray late_tabs{QJsonObject { {"title", "Late"}, { "url", "https://example.org/late" } }};
            const QJsonArray late_windows{QJsonObject { {"title", candidate.window.title}, { "tabs", late_tabs } }};
            send_late({{"op", "capture_snapshot"},
                       {"version", 1},
                       {"browser", "firefox"},
                       {"code", request.value("code")},
                       { "windows",
                         late_windows }});
            QTRY_COMPARE(source->count(), 4);
            QCOMPARE(source->currentData(), chosen);
            QCOMPARE(root->child(0)->checkState(0), Qt::Unchecked);
            QCOMPARE(root->child(1)->checkState(0), Qt::Checked);
            QCOMPARE(root->child(1)->text(0), QString("Second"));
            capture_widget(capture, "workspace-capture-tree.png");
            QTimer::singleShot(0, this, [&] {
                auto *editor = desktop.window->findChild<QDialog *>("workspace_editor");
                QVERIFY(editor);
                auto *name = editor->findChild<QLineEdit *>();
                auto *buttons = editor->findChild<QDialogButtonBox *>();
                QVERIFY(name && buttons);
                name->setText("Selected browser tabs");
                for (auto *button : buttons->buttons())
                    if (buttons->buttonRole(button) == QDialogButtonBox::AcceptRole) {
                        button->click();
                        return;
                    }
                QFAIL("Workspace editor has no save action");
            });
            next->click();
        });
        show_workspace_capture(*desktop.service, context, desktop.window.get(), {candidate});
        host.closeWriteChannel();
        QTRY_COMPARE_WITH_TIMEOUT(host.state(), QProcess::NotRunning, 4000);
        QCOMPARE(desktop.service->catalog().workspaces.size(), 1);
        const auto &saved = desktop.service->catalog().workspaces.front().items.front();
        QVERIFY(saved.browser_set.has_value());
        QCOMPARE(saved.browser_set->urls, QStringList{"https://example.org/second"});
        QCOMPARE(saved.placement, item.placement);
        QVERIFY(saved.launch_profile.isEmpty());
        QTimer::singleShot(0, this, [&] {
            auto *capture = desktop.window->findChild<QDialog *>("workspace_capture_preview");
            QVERIFY(capture);
            capture->reject();
        });
        timeout.start(10000);
        show_workspace_capture(*desktop.service, context, desktop.window.get(), {candidate});
        QCOMPARE(desktop.service->catalog().workspaces.size(), 1);
    }
#ifdef Q_OS_LINUX
    void appimage_hides_browser_extension_actions() {
        QTemporaryDir app_dir;
        QVERIFY(app_dir.isValid());
        const auto bin = app_dir.filePath("usr/bin");
        QVERIFY(QDir().mkpath(bin));
        const auto executable = bin + "/foradeck";
        QVERIFY(QFile::copy(QCoreApplication::applicationFilePath(), executable));
        QFile portable(bin + "/portable.flag");
        QVERIFY(portable.open(QIODevice::WriteOnly));
        portable.close();

        auto environment = QProcessEnvironment::systemEnvironment();
        environment.insert("APPDIR", app_dir.path());
        environment.insert("FORADECK_APPIMAGE", QString{});
        environment.insert("FORADECK_TEST_BROWSER_APPIMAGE", "1");
        QProcess child;
        child.setProcessEnvironment(environment);
        child.start(executable, {"captures_and_imports_saved_tabs_without_extension"});
        QVERIFY2(child.waitForStarted(), qPrintable(child.errorString()));
        QVERIFY2(child.waitForFinished(30000), qPrintable(child.errorString()));
        const auto log = child.readAllStandardOutput() + child.readAllStandardError();
        QVERIFY2(child.exitStatus() == QProcess::NormalExit && child.exitCode() == 0, log.constData());
    }
#endif
#endif

    void browser_previews_use_only_local_favicons() {
        QTemporaryDir profiles;
        QVERIFY(profiles.isValid());
#ifdef Q_OS_WIN
        constexpr auto variable = "APPDATA";
        const auto root = profiles.filePath("Mozilla/Firefox");
#else
        constexpr auto variable = "HOME";
        const auto root = profiles.filePath(".mozilla/firefox");
#endif
        const auto previous_home = qgetenv(variable);
        QVERIFY(qputenv(variable, QFile::encodeName(profiles.path())));
        const auto restore_home =
            qScopeGuard([&] { previous_home.isNull() ? qunsetenv(variable) : qputenv(variable, previous_home); });
        const auto previous_proxy = QNetworkProxy::applicationProxy();
        QNetworkProxy::setApplicationProxy(QNetworkProxy::NoProxy);
        const auto restore_proxy = qScopeGuard([&] { QNetworkProxy::setApplicationProxy(previous_proxy); });
        QTcpServer icon_server;
        QVERIFY(icon_server.listen(QHostAddress::LocalHost));
        QSignalSpy favicon_connections(&icon_server, &QTcpServer::newConnection);
        const auto origin = QString("http://127.0.0.1:%1").arg(icon_server.serverPort());
        const QColor favicon_color("#0ca67f");
        const auto png = [&](const QSize size) {
            QImage image(size, QImage::Format_ARGB32);
            image.fill(favicon_color);
            QByteArray bytes;
            QBuffer buffer(&bytes);
            if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG"))
                return QByteArray{};
            return bytes;
        };
        const auto valid_png = png({16, 16});
        QVERIFY(!valid_png.isEmpty());
        const auto oversized_png = png({1025, 1});
        QVERIFY(!oversized_png.isEmpty());
        QJsonArray tabs;
        const auto add_tab = [&](const QString &path, const QString &icon) {
            const QJsonArray entries{QJsonObject{{"title", path}, {"url", origin + '/' + path}}};
            tabs.append(QJsonObject{{"index", 1}, {"entries", entries}, {"image", icon}});
        };
        add_tab("remote", origin + "/favicon.png");
        add_tab("embedded", "data:image/png;base64," + QString::fromLatin1(valid_png.toBase64()));
        add_tab("missing", {});
        add_tab("percent", "data:image/png," + QString::fromLatin1(valid_png.toPercentEncoding()));
        add_tab("corrupt", "data:image/png;base64,!!!!");
        add_tab("too-wide", "data:image/png;base64," + QString::fromLatin1(oversized_png.toBase64()));
        const QJsonArray windows{QJsonObject{{"selected", 2}, {"tabs", tabs}}};
        const auto session = firefox_session_fixture(QJsonDocument(QJsonObject{{"windows", windows}}).toJson());
        QVERIFY(QDir().mkpath(root + "/test-profile"));
        const auto write = [](const QString &path, const QByteArray &data) {
            QFile file(path);
            return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
        };
        QVERIFY(write(root + "/profiles.ini", "[Profile0]\nName=Fixture\nIsRelative=1\nPath=test-profile\n"));
        QVERIFY(write(root + "/test-profile/sessionstore.jsonlz4", session));

        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        ui_context context;
        context.settings = &desktop.service->settings;
        app_record browser;
#ifdef Q_OS_WIN
        browser.path = desktop.file("firefox.exe", "browser fixture");
#else
        browser.path = desktop.application_file("firefox");
#endif
        browser.name = "Firefox";
        QVERIFY(!browser.path.isEmpty());
        desktop.service->save_application(browser);
        QTRY_COMPARE(desktop.service->catalog().applications.size(), 1);

        const auto check_icons = [&](const auto &row) {
            QCOMPARE(row(0)->text(0), QString("remote"));
            const auto fallback = row(2)->icon(0);
            QVERIFY(!fallback.isNull());
            for (const int index : {0, 4, 5})
                QCOMPARE(row(index)->icon(0).cacheKey(), fallback.cacheKey());
            QVERIFY2(favicon_connections.isEmpty() && !favicon_connections.wait(250),
                     "A browser preview connected to the favicon address");
            for (const int index : {1, 3})
                QTRY_COMPARE(row(index)->icon(0).pixmap(16, 16).toImage().pixelColor(8, 8), favicon_color);
        };
        QTimer::singleShot(0, this, [&] {
            auto *dialog = desktop.window->findChild<QDialog *>("browser_import_dialog");
            QVERIFY(dialog);
            const auto close = qScopeGuard([dialog] {
                if (dialog->result() != QDialog::Accepted)
                    dialog->reject();
            });
            auto *read = dialog->findChild<QPushButton *>("read_saved_browser_tabs");
            auto *preview = dialog->findChild<QTreeWidget *>("browser_import_links");
            QVERIFY(read && preview);
            read->click();
            QTRY_COMPARE(preview->topLevelItemCount(), tabs.size());
            check_icons([preview](const int index) { return preview->topLevelItem(index); });
            preview->topLevelItem(1)->setCheckState(0, Qt::Checked);
            auto *buttons = dialog->findChild<QDialogButtonBox *>();
            QVERIFY(buttons);
            for (auto *button : buttons->buttons())
                if (buttons->buttonRole(button) == QDialogButtonBox::AcceptRole) {
                    QVERIFY(button->isEnabled());
                    button->click();
                    return;
                }
            QFAIL("Browser import has no confirmation action");
        });
        QCOMPARE(import_browser_links(context, desktop.window.get(), browser, 64), QStringList{origin + "/embedded"});

        workspace_capture_candidate candidate;
        candidate.window.executable = browser.path;
        candidate.window.title = "embedded — Mozilla Firefox";
        candidate.item.emplace();
        candidate.item->application_id = desktop.service->catalog().applications.front().id;
        favicon_connections.clear();
        QTimer::singleShot(0, this, [&] {
            auto *dialog = desktop.window->findChild<QDialog *>("workspace_capture_preview");
            QVERIFY(dialog);
            const auto close = qScopeGuard([dialog] { dialog->reject(); });
            auto *tree = dialog->findChild<QTreeWidget *>("workspace_capture_tree");
            auto *source = dialog->findChild<QComboBox *>("workspace_capture_browser_window");
            auto *summary = dialog->findChild<QLabel *>("workspace_capture_summary");
            QVERIFY(tree && source && summary && tree->topLevelItem(0));
            QTRY_COMPARE(source->count(), 2);
            source->setCurrentIndex(1);
            auto *root_row = tree->topLevelItem(0);
            QCOMPARE(root_row->childCount(), tabs.size() + 1);
            check_icons([root_row](const int index) { return root_row->child(index); });
            root_row->child(0)->setCheckState(0, Qt::Unchecked);
            QCOMPARE(summary->text(), QString("Windows: 1 · Tabs: 5"));
        });
        show_workspace_capture(*desktop.service, context, desktop.window.get(), {candidate});
    }

    void captures_and_imports_saved_tabs_without_extension() {
        QTemporaryDir profiles;
        QVERIFY(profiles.isValid());
#ifdef Q_OS_WIN
        constexpr auto variable = "LOCALAPPDATA";
        const QString root = profiles.filePath("Google/Chrome/User Data");
#else
        constexpr auto variable = "XDG_CONFIG_HOME";
        const QString root = profiles.filePath("google-chrome");
#endif
        const auto previous = qgetenv(variable);
        QVERIFY(qputenv(variable, QFile::encodeName(profiles.path())));
        const auto restore_environment =
            qScopeGuard([&] { previous.isNull() ? qunsetenv(variable) : qputenv(variable, previous); });
        const auto write = [&](const QString &path, const QByteArray &data) {
            QFile file(path);
            return file.open(QIODevice::WriteOnly) && file.write(data) == data.size();
        };
        QVERIFY(QDir().mkpath(root + "/Profile 1/Sessions"));
        QVERIFY(QDir().mkpath(root + "/Profile 2/Sessions"));
        QVERIFY(write(root + "/Local State", "{\"profile\":{\"info_cache\":{\"Profile 1\":{\"name\":\"Old profile\"},"
                                             "\"Profile 2\":{\"name\":\"Recent profile\"}}}}"));
        QVERIFY(write(root + "/Profile 1/Sessions/Session_100",
                      chromium_session_fixture("https://example.org/older", 13440349000000000)));
        QVERIFY(write(root + "/Profile 2/Sessions/Session_200",
                      chromium_session_fixture("https://example.org/first", 13440350000000000)));
        QFile older_session(root + "/Profile 1/Sessions/Session_100");
        QVERIFY(older_session.open(QIODevice::ReadWrite));
        QVERIFY(older_session.setFileTime(QDateTime::currentDateTime().addSecs(60), QFileDevice::FileModificationTime));
        older_session.close();
        QImage favicon(16, 16, QImage::Format_ARGB32);
        favicon.fill(QColor("#0ca67f"));
        QByteArray png;
        QBuffer buffer(&png);
        QVERIFY(buffer.open(QIODevice::WriteOnly) && favicon.save(&buffer, "PNG"));
        QVERIFY(write_chromium_favicon_fixture(root + "/Profile 2/Favicons", png));

        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        ui_context context;
        context.settings = &desktop.service->settings;
        app_record browser;
#ifdef Q_OS_WIN
        browser.path = desktop.file("chrome.exe", "browser fixture");
#else
        browser.path = desktop.application_file("google-chrome");
#endif
        browser.name = "Chrome";
        QVERIFY(!browser.path.isEmpty());
        desktop.service->save_application(browser);
        QTRY_COMPARE(desktop.service->catalog().applications.size(), 1);

        QTimer timeout;
        timeout.setSingleShot(true);
        connect(&timeout, &QTimer::timeout, this, [&] {
            for (auto *dialog : desktop.window->findChildren<QDialog *>())
                if (dialog->isModal() && dialog->isVisible())
                    dialog->reject();
        });
        const auto confirm = [](QDialog *dialog) {
            auto *buttons = dialog->findChild<QDialogButtonBox *>();
            QVERIFY(buttons);
            for (auto *button : buttons->buttons())
                if (buttons->buttonRole(button) == QDialogButtonBox::AcceptRole) {
                    QVERIFY(button->isEnabled());
                    button->click();
                    return;
                }
            QFAIL("Dialog has no confirmation action");
        };
#ifdef FORADECK_ENABLE_BROWSER_EXTENSION
        const bool offer_extension = !qEnvironmentVariableIsSet("FORADECK_TEST_BROWSER_APPIMAGE");
#else
        constexpr bool offer_extension = false;
#endif
        QTimer::singleShot(0, this, [&] {
            auto *dialog = desktop.window->findChild<QDialog *>("browser_import_dialog");
            QVERIFY(dialog);
            QCOMPARE(dialog->findChild<QLineEdit *>("browser_import_code") != nullptr, offer_extension);
            auto *read = dialog->findChild<QPushButton *>("read_saved_browser_tabs");
            auto *preview = dialog->findChild<QTreeWidget *>("browser_import_links");
            QVERIFY(read && preview);
            read->click();
            QTRY_COMPARE(preview->topLevelItemCount(), 2);
            QVERIFY(!dialog->findChild<QComboBox *>("saved_browser_windows"));
            QCOMPARE(preview->topLevelItem(1)->icon(0).pixmap(16, 16).toImage().pixelColor(8, 8), QColor("#0ca67f"));
            preview->topLevelItem(0)->setCheckState(0, Qt::Checked);
            confirm(dialog);
        });
        timeout.start(10000);
        const auto imported = import_browser_links(context, desktop.window.get(), browser, 64);
        QCOMPARE(imported, QStringList{"https://example.org/first"});

        workspace_capture_candidate candidate;
        candidate.window.executable = browser.path;
        candidate.window.title = "page - Google Chrome";
        candidate.item.emplace();
        candidate.item->application_id = desktop.service->catalog().applications.front().id;
        QVector<workspace_capture_candidate> candidates{candidate};
        workspace_capture_candidate unmatched;
        unmatched.window.title = "Application window with a longer title and no library match";
        unmatched.window.executable = desktop.application_file("uncatalogued-tool");
        QVERIFY(!unmatched.window.executable.isEmpty());
        unmatched.issue = "No matching library application";
        candidates.append(unmatched);
        for (int index = 0; index < 5; ++index) {
            auto another = candidate;
            another.window.executable.clear();
            another.window.title = QString("Another opened window %1").arg(index);
            candidates.append(std::move(another));
        }
        candidates.append(candidate);
        QTimer::singleShot(0, this, [&] {
            auto *capture = desktop.window->findChild<QDialog *>("workspace_capture_preview");
            QVERIFY(capture);
            auto *tree = capture->findChild<QTreeWidget *>("workspace_capture_tree");
            QVERIFY(tree && tree->topLevelItem(0));
            auto *root = tree->topLevelItem(0);
            const auto sources = capture->findChildren<QComboBox *>("workspace_capture_browser_window");
            QCOMPARE(sources.size(), 2);
            QTRY_COMPARE(sources[0]->count(), 3);
            QCOMPARE(sources[1]->count(), 3);
            QCOMPARE(sources[0]->currentIndex(), 0);
            QCOMPARE(sources[1]->currentIndex(), 0);
            auto *summary = capture->findChild<QLabel *>("workspace_capture_summary");
            QVERIFY(summary);
            QCOMPARE(summary->text(), QString("Windows: 1 · Tabs: 0"));
            int recent_profile = -1;
            for (int index = 1; index < sources[0]->count(); ++index)
                if (sources[0]->itemText(index).contains("Profile 2"))
                    recent_profile = index;
            QVERIFY(recent_profile > 0);
            sources[0]->setCurrentIndex(recent_profile);
            QCOMPARE(capture->findChild<QPushButton *>("connect_capture_browser") != nullptr, offer_extension);
            auto *manual = tree->itemWidget(tree->topLevelItem(1), 1);
            QVERIFY(manual);
            QVERIFY(tree->columnWidth(1) >= manual->minimumSizeHint().width());
            const auto available = capture->screen()->availableGeometry().size();
            QVERIFY(capture->width() <= available.width());
            QVERIFY(capture->height() <= available.height());
            const auto title_width = tree->fontMetrics().horizontalAdvance(unmatched.window.title);
            if (available.width() >= title_width + tree->columnWidth(1) + 120)
                QVERIFY(tree->columnWidth(0) >= title_width + tree->indentation() + tree->iconSize().width());
            QTRY_VERIFY(tree->verticalScrollBar()->maximum() == 0 || capture->height() >= available.height() - 64);
            capture_widget(capture, "workspace-capture-fit.png");
            QCOMPARE(root->child(0)->data(0, Qt::UserRole).toString(), "https://example.org/first");
            QCOMPARE(root->child(1)->data(0, Qt::UserRole).toString(), "https://example.org/second");
            QCOMPARE(root->child(1)->icon(0).pixmap(16, 16).toImage().pixelColor(8, 8), QColor("#0ca67f"));
            root->child(0)->setCheckState(0, Qt::Unchecked);
            sources[0]->setCurrentIndex(0);
            sources[0]->setCurrentIndex(recent_profile);
            QCOMPARE(root->child(0)->checkState(0), Qt::Unchecked);
            auto *next = capture->findChild<QPushButton *>("workspace_capture_continue");
            QVERIFY(next);
            auto *other = tree->topLevelItem(tree->topLevelItemCount() - 1);
            other->setCheckState(0, Qt::Checked);
            sources[1]->setCurrentIndex(recent_profile);
            QVERIFY(!next->isEnabled());
            sources[1]->setCurrentIndex(recent_profile == 1 ? 2 : 1);
            QVERIFY(next->isEnabled());
            other->setCheckState(0, Qt::Unchecked);
            QTimer::singleShot(0, this, [&] {
                auto *editor = desktop.window->findChild<QDialog *>("workspace_editor");
                QVERIFY(editor);
                auto *name = editor->findChild<QLineEdit *>();
                QVERIFY(name);
                name->setText("Saved session");
                editor->reject();
            });
            next->click();
            QVERIFY(capture->isVisible());
            QCOMPARE(root->child(0)->checkState(0), Qt::Unchecked);
            QCOMPARE(root->child(1)->checkState(0), Qt::Checked);
            QTimer::singleShot(0, this, [&] {
                auto *editor = desktop.window->findChild<QDialog *>("workspace_editor");
                QVERIFY(editor);
                auto *name = editor->findChild<QLineEdit *>();
                QVERIFY(name);
                QCOMPARE(name->text(), "Saved session");
                confirm(editor);
            });
            next->click();
        });
        timeout.start(10000);
        show_workspace_capture(*desktop.service, context, desktop.window.get(), candidates);
        QTRY_COMPARE(desktop.service->catalog().workspaces.size(), 1);
        const auto &saved = desktop.service->catalog().workspaces.front().items.front();
        QVERIFY(saved.browser_set.has_value());
        QCOMPARE(saved.browser_set->urls, QStringList{"https://example.org/second"});
        QCOMPARE(saved.launch_profile, "profile:Profile 2");
        const auto launch = Application::with_workspace_browser_set(browser, saved.launch_profile, *saved.browser_set);
        QVERIFY(launch.arguments.contains("--profile-directory=\"Profile 2\""));
        QVERIFY(launch.arguments.endsWith("\"https://example.org/second\""));

        desktop.service->navigate("workspaces");
        auto *page = desktop.window->findChild<QWidget *>("workspaces");
        QVERIFY(page);
        const auto workspace_buttons = page->findChildren<QPushButton *>();
        const auto create = std::ranges::find(workspace_buttons, QString("New workspace"), &QPushButton::text);
        QVERIFY(create != workspace_buttons.end());
        auto renamed = desktop.service->catalog().applications.front();
        renamed.name = "Renamed Chrome";
        auto replacement = renamed;
#ifdef Q_OS_WIN
        replacement.path = desktop.file("msedge.exe", "browser fixture");
#else
        replacement.path = desktop.application_file("microsoft-edge");
#endif
        QVERIFY(!replacement.path.isEmpty());
        replacement.name = "Edge";
        bool confirmed_import = false;
        QTimer::singleShot(0, this, [&] {
            auto *workspace = desktop.window->findChild<QDialog *>("workspace_editor");
            QVERIFY(workspace);
            auto *add_set = workspace->findChild<QPushButton *>("add_browser_set");
            QVERIFY(add_set);
            QTimer::singleShot(0, this, [&] {
                auto *editor = workspace->findChild<QDialog *>("browser_set_editor");
                QVERIFY(editor);
                auto *urls = editor->findChild<QPlainTextEdit *>("browser_set_urls");
                const auto editor_buttons = editor->findChildren<QPushButton *>();
                const auto from_browser =
                    std::ranges::find(editor_buttons, QString("From browser…"), &QPushButton::text);
                QVERIFY(urls && from_browser != editor_buttons.end());
                QTimer::singleShot(0, this, [&] {
                    auto *import = editor->findChild<QDialog *>("browser_import_dialog");
                    QVERIFY(import);
                    auto *read = import->findChild<QPushButton *>("read_saved_browser_tabs");
                    auto *preview = import->findChild<QTreeWidget *>("browser_import_links");
                    QVERIFY(read && preview);
                    desktop.service->save_application(renamed);
                    QTRY_COMPARE(desktop.service->catalog().applications.front().name, renamed.name);
                    read->click();
                    QTRY_COMPARE(preview->topLevelItemCount(), 2);
                    preview->topLevelItem(0)->setCheckState(0, Qt::Checked);
                    desktop.service->save_application(replacement);
                    QTRY_COMPARE(desktop.service->catalog().applications.front().path, replacement.path);
                    confirm(import);
                    confirmed_import = import->result() == QDialog::Accepted;
                });
                (*from_browser)->click();
                editor->reject();
                QVERIFY(urls->toPlainText().isEmpty());
            });
            add_set->click();
            workspace->reject();
        });
        timeout.start(10000);
        (*create)->click();
        QVERIFY(confirmed_import);
    }

#ifdef FORADECK_ENABLE_BROWSER_EXTENSION
    void browser_import_response_has_one_deadline() {
        const auto code = QUuid::createUuid().toString(QUuid::Id128).left(16);
        QLocalServer server;
        server.setSocketOptions(QLocalServer::UserAccessOption);
        QVERIFY2(server.listen(browser_import::server_name(code)), qPrintable(server.errorString()));
        QProcess host;
        host.start(browser_host_program(host), {browser_import::chromium_origin});
        QVERIFY2(host.waitForStarted(), qPrintable(host.errorString()));
        const QJsonObject payload{{"version", 1}, {"code", code}, {"browser", "chrome"}, { "source", "tabs" }};
        const auto message = QJsonDocument(payload).toJson(QJsonDocument::Compact);
        const auto size = static_cast<quint32>(message.size());
        host.write(reinterpret_cast<const char *>(&size), sizeof(size));
        host.write(message);
        host.closeWriteChannel();
        QTRY_VERIFY(server.hasPendingConnections());
        auto *peer = server.nextPendingConnection();
        QTRY_VERIFY(peer->canReadLine());
        QCOMPARE(peer->readLine(), message + '\n');
        QTimer::singleShot(1750, Qt::PreciseTimer, peer, [peer] { peer->write("{\"status\":"); });
        QTimer::singleShot(3500, Qt::PreciseTimer, peer, [peer] {
            if (peer->state() == QLocalSocket::ConnectedState)
                peer->write("\"ok\"}\n");
        });
        QTRY_COMPARE(host.state(), QProcess::NotRunning);
        QCOMPARE(host.exitCode(), 0);
        const auto expected = QByteArray(R"({"status":"unavailable"})");
        QCOMPARE(host.readAllStandardOutput().sliced(sizeof(size)), expected);
    }

    void browser_import_requires_review_data() {
        QTest::addColumn<QString>("family");
        QTest::addColumn<QString>("source");
        QTest::newRow("profile-tabs") << QString("chrome") << QString("tabs");
        QTest::newRow("firefox-window-tabs") << QString("firefox") << QString("window_tabs");
    }

    void browser_import_requires_review() {
        QFETCH(QString, family);
        QFETCH(QString, source);
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        ui_context context;
        context.settings = &desktop.service->settings;
        QProcess host;
        QTimer timeout;
        timeout.setSingleShot(true);
        connect(&timeout, &QTimer::timeout, this, [&] {
            if (auto *dialog = desktop.window->findChild<QDialog *>("browser_import_dialog"))
                dialog->reject();
        });
        timeout.start(6000);
        QTimer::singleShot(0, this, [&] {
            auto *dialog = desktop.window->findChild<QDialog *>("browser_import_dialog");
            QVERIFY(dialog);
            auto *code = dialog->findChild<QLineEdit *>("browser_import_code");
            auto *preview = dialog->findChild<QTreeWidget *>("browser_import_links");
            auto *buttons = dialog->findChild<QDialogButtonBox *>();
            QVERIFY(code && preview && buttons);
            const QJsonArray links{QJsonObject{{"title", "First"},
                                               { "url",
                                                 "https://example.org/first" }},
                                   QJsonObject{{"title", "Local"},
                                               { "url",
                                                 "file:///local" }},
                                   QJsonObject {
                                       {"title", "Second"},
                                       { "url",
                                         "https://example.org/second" }
                                   }};
            const QJsonObject payload{{"version", 1}, {"code", code->text()}, {"browser", family}, {"source", source}, {
                                          "links",
                                          links
                                      }};
            const auto json = QJsonDocument(payload).toJson(QJsonDocument::Compact);
            const auto size = static_cast<quint32>(json.size());
            host.start(browser_host_program(host), family == "firefox"
                                                       ? QStringList{"manifest.json", browser_import::firefox_id}
                                                       : QStringList{browser_import::chromium_origin});
            QVERIFY2(host.waitForStarted(), qPrintable(host.errorString()));
            host.write(reinterpret_cast<const char *>(&size), sizeof(size));
            host.write(json);
            host.closeWriteChannel();
            QTRY_COMPARE(preview->topLevelItemCount(), 2);
            const auto candidates = buttons->buttons();
            const auto accept = std::ranges::find_if(
                candidates, [&](auto *button) { return buttons->buttonRole(button) == QDialogButtonBox::AcceptRole; });
            QVERIFY(accept != candidates.end());
            QVERIFY(!(*accept)->isEnabled());
            capture_widget(dialog, "browser-import.png");
            preview->topLevelItem(1)->setCheckState(0, Qt::Checked);
            QVERIFY((*accept)->isEnabled());
            (*accept)->click();
        });
        app_record browser;
        browser.name = family;
#ifdef Q_OS_WIN
        browser.path = desktop.file(family + ".exe", "browser fixture");
#else
        browser.path = desktop.application_file(family);
#endif
        QVERIFY(!browser.path.isEmpty());
        const auto selected = import_browser_links(context, desktop.window.get(), browser, 64);
        QCOMPARE(selected, QStringList{"https://example.org/second"});
        QTRY_COMPARE(host.state(), QProcess::NotRunning);
        QVERIFY(host.readAllStandardOutput().contains(R"({"status":"ok"})"));
        desktop.service->save_application(browser);
        QTRY_COMPARE(desktop.service->catalog().applications.size(), 1);
        workspace_item item;
        item.application_id = desktop.service->catalog().applications.front().id;
        item.reuse_existing = false;
        item.browser_set = workspace_browser_set{false, selected};
        desktop.service->save_workspace({0, "Saved tabs", { item }});
        QTRY_COMPARE(desktop.service->catalog().workspaces.size(), 1);
        const auto &saved = desktop.service->catalog().workspaces.front().items.front();
        QVERIFY(saved.browser_set.has_value());
        QCOMPARE(saved.browser_set->urls, selected);
        QCOMPARE(saved.placement, item.placement);
    }
#endif

    void library_search_reveals_its_results() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        auto *input = desktop.window->findChild<QLineEdit *>("search_input");
        QVERIFY(input);
        input->setText("draft");
        for (const auto *section : {"plugins", "workspaces", "files", "scenarios", "favorites", "running"}) {
            service.navigate(section);
            desktop.trigger("focus_search");
            const bool filtered = QString(section) == "favorites" || QString(section) == "running";
            QCOMPARE(service.section(), filtered ? QString(section) : QStringLiteral("library"));
            QVERIFY(input->isVisible());
            QCOMPARE(input->selectedText(), QString("draft"));
        }
        for (const auto *section : {"scenarios", "files"}) {
            service.navigate(section);
            input->selectAll();
            QTest::keyClicks(input, "notes");
            QCOMPARE(service.section(), QString("library"));
            QTRY_COMPARE(service.filter.text(), QString("notes"));
        }
        desktop.enable_file_search();
        desktop.trigger("focus_search");
        QVERIFY(service.file_search_active());
    }

    void search_hint_tracks_remapped_shortcut() {
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        auto *search = desktop.window->findChild<QLineEdit *>("search_input");
        auto *action = desktop.window->findChild<QAction *>("focus_search");
        QVERIFY(search);
        auto *hint = search->findChild<QLabel *>("search_shortcut_hint");
        QVERIFY(action);
        QVERIFY(hint);
        const auto updated = QKeySequence("Ctrl+Shift+K");
        action->setShortcut(updated);
        QCOMPARE(hint->text(), updated.toString(QKeySequence::NativeText));
        search->setText(QString::fromUtf8("пример"));
        QVERIFY(hint->isHidden());
        search->clear();
        QCOMPARE(!hint->isHidden(), search->textMargins().right() > 0);
        action->setShortcut({});
        QVERIFY(hint->isHidden());
    }

    void mode_switch_keeps_toolbar_buttons_in_place() {
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        auto exclusions = FileManager::volume_roots();
        for (const auto location :
             {QStandardPaths::DesktopLocation, QStandardPaths::DocumentsLocation, QStandardPaths::DownloadLocation})
            exclusions.append(QStandardPaths::writableLocation(location));
        desktop.service->files->configure(file_search_mode::basic, {}, exclusions);
        auto *group = desktop.window->findChild<QWidget *>("file_search_switch");
        auto *add = desktop.window->findChild<QPushButton *>("contextual_add");
        QVERIFY(group);
        QVERIFY(add);
        QTRY_VERIFY(group->isVisible());
        auto *applications = group->findChild<QPushButton *>("search_applications");
        auto *files = group->findChild<QPushButton *>("search_files");
        QVERIFY(applications);
        QVERIFY(files);

        QCoreApplication::processEvents();
        const auto geometry = [&](const QWidget *widget) {
            return QRect(widget->mapTo(desktop.window.get(), QPoint{}), widget->size());
        };
        const auto group_geometry = geometry(group);
        const auto add_geometry = geometry(add);
        auto *search = desktop.window->findChild<QLineEdit *>("search_input");
        QVERIFY(search);
        const auto search_geometry = geometry(search);
        QVERIFY(add->width() >= add->sizeHint().width());
        files->click();
        QVERIFY(desktop.service->file_search_active());
        QCoreApplication::processEvents();
        QCOMPARE(geometry(group), group_geometry);
        QCOMPARE(geometry(add), add_geometry);
        QCOMPARE(geometry(search), search_geometry);
        QVERIFY(add->width() >= add->sizeHint().width());

        applications->click();
        QVERIFY(!desktop.service->file_search_active());
        QCoreApplication::processEvents();
        QCOMPARE(geometry(group), group_geometry);
        QCOMPARE(geometry(add), add_geometry);
        QCOMPARE(geometry(search), search_geometry);
    }

    void mode_pill_reverses_from_the_current_frame() {
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        auto exclusions = FileManager::volume_roots();
        for (const auto location :
             {QStandardPaths::DesktopLocation, QStandardPaths::DocumentsLocation, QStandardPaths::DownloadLocation})
            exclusions.append(QStandardPaths::writableLocation(location));
        desktop.service->files->configure(file_search_mode::basic, {}, exclusions);
        auto *group = desktop.window->findChild<QWidget *>("file_search_switch");
        QVERIFY(group);
        auto *files = group->findChild<QPushButton *>("search_files");
        auto *applications = group->findChild<QPushButton *>("search_applications");
        auto *motion = group->findChild<QVariantAnimation *>();
        QVERIFY(files);
        QVERIFY(applications);
        QVERIFY(motion);
        QTRY_VERIFY(group->isVisible());
        QCoreApplication::processEvents();
        desktop.service->settings.setValue("appearance/animations", true);
        emit desktop.service->appearance_changed();
        QCoreApplication::processEvents();
        files->click();
        QVERIFY(desktop.service->file_search_active());
        QVERIFY(files->isChecked());
        if (desktop_platform::animations_enabled()) {
            QCOMPARE(motion->state(), QAbstractAnimation::Running);
            motion->setCurrentTime(motion->duration() / 3);
            const auto frame = motion->currentValue().toRect();
            QVERIFY(frame != applications->geometry());
            QVERIFY(frame != files->geometry());
            applications->click();
            QCOMPARE(motion->startValue().toRect(), frame);
        } else {
            applications->click();
        }
        QVERIFY(!desktop.service->file_search_active());
        QVERIFY(applications->isChecked());
        desktop.service->settings.setValue("appearance/animations", false);
        emit desktop.service->appearance_changed();
        QTRY_COMPARE(motion->state(), QAbstractAnimation::Stopped);
        QTRY_COMPARE(motion->currentValue().toRect(), applications->geometry());
        desktop.service->files->configure(file_search_mode::off);
        QVERIFY(group->isHidden());
    }

    void path_search_recognizes_saved_files_data() {
        QTest::addColumn<bool>("compact");
        QTest::newRow("library") << false;
        QTest::newRow("quick-search") << true;
    }

    void path_search_recognizes_saved_files() {
        QFETCH(bool, compact);
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        desktop.enable_file_search();
        const auto path = desktop.file("note.txt", "notes");
        QVERIFY(!path.isEmpty());
        service.files->set_saved(path, true);
        QTRY_VERIFY(!service.profile_busy());
        QLineEdit input;
        SearchResults view(service, input, compact, nullptr, !compact);
        view.show();
        input.setText(QDir::toNativeSeparators(path));
        QTRY_COMPARE(view.model()->index(0, 0).data().toString(), QString("note.txt"));
        view.setCurrentIndex(view.model()->index(0, 0));
        view.show_actions();
        auto *menu = view.findChild<QMenu *>();
        QVERIFY(menu && !menu->actions().isEmpty());
        auto *action = menu->actions().last();
        QCOMPARE(action->text(), QString("Remove from My files"));
        action->trigger();
        menu->close();
        QTRY_VERIFY(!service.profile_busy());
        QVERIFY(service.files->persisted_saved_paths().isEmpty());
        QVERIFY(QFile::exists(path));
    }

    void hidden_application_actions_follow_page_changes() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        app_record record;
        record.name = "Visible";
        record.path = desktop.application_file("visible");
        QVERIFY(!record.path.isEmpty());
        QVERIFY(service.save_application(record));
        QTRY_COMPARE(service.catalog().applications.size(), 1);
        service.select(service.catalog().applications.front().id);
        const auto enabled = [&](const QString &name) {
            const auto *action = desktop.window->findChild<QAction *>(name);
            return action && action->isEnabled();
        };
        QVERIFY(enabled("launch") && enabled("remove_application"));
        for (const auto *page : {"plugins", "scenarios", "workspaces"}) {
            service.navigate(page);
            for (const auto *name : {"launch", "new_instance", "edit_application", "remove_application", "favorite",
                                     "open_folder", "copy_path", "bulk_edit"})
                QVERIFY2(!enabled(name), name);
        }
        service.navigate("library");
        QVERIFY(enabled("launch") && enabled("remove_application"));
    }

    void file_tags_never_leave_invisible_filters_data() {
        QTest::addColumn<QString>("action");
        for (const auto *name : {"applications", "disable", "untag", "rename"})
            QTest::newRow(name) << QString(name);
    }

    void file_tags_never_leave_invisible_filters() {
        QFETCH(QString, action);
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        app_record record;
        record.name = "Notes";
        record.path = desktop.application_file("notes");
        record.tags = {"Work"};
        QVERIFY(service.save_application(record));
        QTRY_COMPARE(service.catalog().applications.size(), 1);
        desktop.enable_file_search();
        const auto path = desktop.file("note.txt", "notes");
        QVERIFY(!path.isEmpty());
        service.files->update_metadata(path, {"Work", "Paper"}, false);
        service.navigate_tags("library", {"Work", "Paper"});
        auto *tags = desktop.window->findChild<QListWidget *>("tag_list");
        QVERIFY(tags);
        QCOMPARE(tags->selectedItems().size(), 2);
        if (action == "applications") {
            auto *applications = desktop.window->findChild<QPushButton *>("search_applications");
            QVERIFY(applications);
            applications->click();
        } else if (action == "disable") {
            service.files->configure(file_search_mode::off, {}, {});
        } else if (action == "untag") {
            service.files->update_metadata(path, {"Work"}, false);
        } else {
            QVERIFY(service.save_tag("Paper", "Book"));
            QTRY_COMPARE(service.files->tag_names(), QStringList({"Book", "Work"}));
            QCOMPARE(service.tags(), QStringList({"Work", "Book"}));
            return;
        }
        QCOMPARE(tags->count(), 1);
        QCOMPARE(service.tags(), QStringList{"Work"});
        QCOMPARE(service.filter.rowCount(), 1);
    }

    void file_search_hints_use_file_tags() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        desktop.enable_file_search();
        const auto path = desktop.file("tagged.txt", "notes");
        QVERIFY(!path.isEmpty());
        service.files->update_metadata(path, {"homework"}, false);
        QVERIFY(!service.catalog().tags.contains("homework"));
        for (const bool compact : {false, true}) {
            QLineEdit input;
            SearchResults view(service, input, compact, nullptr, !compact);
            const auto hint = [&] { return view.model()->index(0, 0).data().toString(); };
            input.setText("missing-note #unknown");
            QTRY_COMPARE(hint(), QString("Unknown tags: unknown"));
            input.setText("missing-note #homework");
            QTRY_COMPARE(hint(), QString("No results"));
            input.setText("missing-note -#homework #unknown");
            QTRY_COMPARE(hint(), QString("Unknown tags: unknown"));
        }
    }

    void file_search_tracks_usage_history() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        desktop.enable_file_search();
        const auto first = desktop.file("report-a.txt", "first");
        const auto second = desktop.file("report-b.txt", "second");
        QVERIFY(!first.isEmpty() && !second.isEmpty());
        service.files->save_files({first, second}, &service,
                                  [](const auto &result) { QCOMPARE(result.added.size(), 2); });
        QTRY_VERIFY(!service.profile_busy());
        for (const bool compact : {false, true}) {
            QLineEdit input;
            SearchResults view(service, input, compact, nullptr, !compact);
            view.set_sort_mode(2);
            input.setText("report-?.txt");
            const auto top = [&] { return view.model()->index(0, 0).data().toString(); };
            QTRY_COMPARE(view.result_count(), 2);
            QCOMPARE(top(), QString("report-a.txt"));
            service.record_file_use(second);
            QTRY_COMPARE(top(), QString("report-b.txt"));
            service.clear_history();
            QTRY_COMPARE(top(), QString("report-a.txt"));
        }
    }

    void quick_search_distinguishes_files_by_folder() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        desktop.enable_file_search();
        const auto folder = QFileInfo(service.settings.fileName()).dir();
        QVERIFY(folder.mkdir("first") && folder.mkdir("second"));
        const auto first = desktop.file("first/report.txt", "first");
        const auto second = desktop.file("second/report.txt", "second");
        QVERIFY(!first.isEmpty() && !second.isEmpty());
        service.files->save_files({first, second}, &service,
                                  [](const auto &result) { QCOMPARE(result.added.size(), 2); });
        QTRY_VERIFY(!service.profile_busy());
        QLineEdit input;
        SearchResults view(service, input, true, nullptr);
        input.setText("report.txt");
        QTRY_COMPARE(view.result_count(), 2);
        QSet<QString> folders;
        for (int row = 0; row < 2; ++row) {
            const auto item = view.model()->index(row, 0);
            QCOMPARE(item.data().toString(), QString("report.txt"));
            folders.insert(FileManager::saved_path_identity(item.data(Qt::AccessibleDescriptionRole).toString()));
        }
        QCOMPARE(folders, (QSet<QString>{FileManager::saved_path_identity(folder.filePath("first")),
                                         FileManager::saved_path_identity(folder.filePath("second"))}));
    }

    void hidden_quick_search_does_not_repeat_the_library_file_query() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        desktop.enable_file_search();
        service.set_searching_files(false);
        const auto path = desktop.file("visible-report.txt", "notes");
        QVERIFY(!path.isEmpty());
        service.files->save_files({path}, &service, [](const auto &result) { QCOMPARE(result.added.size(), 1); });
        QTRY_VERIFY(!service.profile_busy());
        QCoreApplication::processEvents();

        QWidget *overlay = nullptr;
        for (auto *widget : QApplication::topLevelWidgets())
            if (widget->objectName() == "search_overlay")
                overlay = widget;
        QVERIFY(overlay && !overlay->isVisible());
        auto *quick = overlay->findChild<SearchResults *>();
        auto *library = desktop.window->findChild<SearchResults *>("file_list");
        auto *files = desktop.window->findChild<QPushButton *>("search_files");
        auto *applications = desktop.window->findChild<QPushButton *>("search_applications");
        QVERIFY(quick && library && files && applications);
        // Keep the saved fixture ahead of indexed files even after a scan fills the 30-row overlay.
        quick->set_sort_mode(3);
        library->set_sort_mode(3);
        const auto has_report = [](const SearchResults *results) {
            const auto *model = results->model();
            return !model
                        ->match(model->index(0, 0), Qt::DisplayRole, QString("visible-report.txt"), 1, Qt::MatchExactly)
                        .isEmpty();
        };
        for (int pass = 0; pass < 2; ++pass) {
            // A cancelled query from the visible overlay deletes its watcher only after the worker finishes.
            QTRY_VERIFY(quick->findChildren<QFutureWatcherBase *>().isEmpty());
            files->click();
            QVERIFY(quick->findChildren<QFutureWatcherBase *>().isEmpty());
            QTRY_VERIFY(has_report(library));
            desktop.window->show_overlay();
            QTRY_VERIFY(has_report(quick));
            overlay->hide();
            applications->click();
        }
    }

    void refreshing_the_index_updates_visible_results_without_another_search() {
        // The default temporary folder may be a tmpfs, intentionally excluded from indexing.
        QTemporaryDir source(QDir::current().absoluteFilePath("file-source-XXXXXX"));
        QVERIFY(source.isValid());
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        QVERIFY(QFile(source.filePath("scan-live-first.txt")).open(QIODevice::WriteOnly));
        desktop.index_fixture(source.path());
        QTRY_VERIFY(!service.files->sources().isEmpty());
        auto *search = desktop.window->findChild<QLineEdit *>("search_input");
        auto *view = desktop.window->findChild<SearchResults *>("file_list");
        QVERIFY(search && view);
        search->setText("scan-live-*.txt");
        service.set_searching_files(true);
        QTRY_COMPARE(view->result_count(), 1);
        const auto selected = service.selected_file();
        QVERIFY(selected.endsWith("scan-live-first.txt"));

        QVERIFY(QFile(source.filePath("scan-live-second.txt")).open(QIODevice::WriteOnly));
        QSignalSpy resets(view->model(), &QAbstractItemModel::modelReset);
        service.files->rescan();
        QCOMPARE(view->result_count(), 1);
        QTRY_COMPARE(view->result_count(), 2);
        QCOMPARE(resets.size(), 1);
        QCOMPARE(service.selected_file(), selected);
        QCOMPARE(search->text(), QString("scan-live-*.txt"));
    }

    void file_actions_shortcut_works_from_the_results_data() {
        QTest::addColumn<bool>("cards");
        QTest::newRow("list") << false;
        QTest::newRow("cards") << true;
    }

    void file_actions_shortcut_works_from_the_results() {
        QFETCH(bool, cards);
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        desktop.service->settings.setValue("files/view", cards ? 1 : 0);
        desktop.reopen();
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        desktop.enable_file_search();
        const auto first = desktop.file("invoice-a.txt", "notes");
        const auto second = desktop.file("invoice-b.txt", "notes");
        service.files->save_files({first, second}, &service,
                                  [](const auto &result) { QCOMPARE(result.added.size(), 2); });
        QTRY_VERIFY(!service.profile_busy());
        auto *input = desktop.window->findChild<QLineEdit *>("search_input");
        auto *view = desktop.window->findChild<QAbstractItemView *>(cards ? "file_cards" : "file_list");
        QVERIFY(input && view);
        input->setText("invoice-*.txt");
        QTRY_VERIFY(view->isVisible() && view->model()->rowCount() == 2);
        desktop.window->activateWindow();
        view->setFocus();
        QTRY_VERIFY(view->hasFocus());
        view->setCurrentIndex(view->model()->index(1, 0));
        const auto path = service.selected_file();
        QVERIFY(!path.isEmpty());
        QTest::keyClick(view, Qt::Key_F10, Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(qobject_cast<QMenu *>(QApplication::activePopupWidget()), 1000);
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        QTest::keyClick(menu, Qt::Key_Escape);
        QTRY_VERIFY(!QApplication::activePopupWidget());
        QCOMPARE(service.selected_file(), path);
    }

    void moving_a_favorite_keeps_the_file_in_view() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        desktop.enable_file_search();
        QStringList paths;
        for (int i = 0; i < 40; ++i)
            paths.append(desktop.file(QString("invoice-%1.txt").arg(i, 2, 10, QChar('0')), "a"));
        service.files->save_files(paths, &service, [](const auto &result) { QCOMPARE(result.added.size(), 40); });
        QTRY_VERIFY(!service.profile_busy());
        auto *input = desktop.window->findChild<QLineEdit *>("search_input");
        auto *view = desktop.window->findChild<SearchResults *>("file_list");
        QVERIFY(input && view);
        view->set_sort_mode(3);
        input->setText("invoice-*.txt");
        QTRY_COMPARE(view->result_count(), 40);
        const auto visible = [view] {
            return view->viewport()->rect().intersects(view->visualRect(view->currentIndex()));
        };
        view->setCurrentIndex(view->model()->index(36, 0));
        view->scrollTo(view->currentIndex(), QAbstractItemView::PositionAtCenter);
        QTRY_VERIFY(visible());
        const auto selected = service.selected_file();
        view->toggle_favorite();
        QTRY_COMPARE(view->currentIndex().row(), 0);
        QCOMPARE(service.selected_file(), selected);
        QVERIFY(visible());
        view->toggle_favorite();
        QTRY_COMPARE(view->currentIndex().row(), 36);
        QCOMPARE(service.selected_file(), selected);
        QVERIFY(visible());
    }

    void empty_favorites_clear_the_file_inspector() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        desktop.enable_file_search();
        const auto path = desktop.file("invoice.txt", "a");
        service.files->save_files({path}, &service, [](const auto &result) { QCOMPARE(result.added.size(), 1); });
        QTRY_VERIFY(!service.profile_busy());
        service.files->update_metadata(path, {}, true);
        auto *input = desktop.window->findChild<QLineEdit *>("search_input");
        auto *view = desktop.window->findChild<SearchResults *>("file_list");
        QVERIFY(input && view);
        input->setText("invoice*.txt");
        service.navigate("favorites");
        QTRY_COMPARE(view->result_count(), 1);
        const auto selected = service.selected_file();
        QVERIFY(selected.endsWith("invoice.txt"));
        view->toggle_favorite();
        QTRY_COMPARE(view->result_count(), 0);
        QVERIFY(!view->currentIndex().isValid());
        QVERIFY(service.selected_file().isEmpty());
        service.navigate("library");
        QTRY_COMPARE(view->result_count(), 1);
        QCOMPARE(service.selected_file(), selected);
    }

    void removing_a_favorite_selects_a_neighboring_file() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        desktop.enable_file_search();
        const QStringList paths{desktop.file("invoice-a.txt", "a"), desktop.file("invoice-b.txt", "b"),
                                desktop.file("invoice-c.txt", "c")};
        service.files->save_files(paths, &service, [](const auto &result) { QCOMPARE(result.added.size(), 3); });
        QTRY_VERIFY(!service.profile_busy());
        for (const auto &path : paths)
            service.files->update_metadata(path, {}, true);
        auto *input = desktop.window->findChild<QLineEdit *>("search_input");
        auto *view = desktop.window->findChild<SearchResults *>("file_list");
        QVERIFY(input && view);
        view->set_sort_mode(1);
        input->setText("invoice-*.txt");
        service.navigate("favorites");
        QTRY_COMPARE(view->result_count(), 3);
        view->setCurrentIndex(view->model()->index(1, 0));
        view->scrollTo(view->currentIndex());
        QTRY_VERIFY(view->viewport()->rect().intersects(view->visualRect(view->currentIndex())));
        QVERIFY(service.selected_file().endsWith("invoice-b.txt"));
        view->toggle_favorite();
        QTRY_COMPARE(view->result_count(), 2);
        QCOMPARE(view->currentIndex().row(), 1);
        QVERIFY(service.selected_file().endsWith("invoice-c.txt"));
        view->toggle_favorite();
        QTRY_COMPARE(view->result_count(), 1);
        QCOMPARE(view->currentIndex().row(), 0);
        QVERIFY(service.selected_file().endsWith("invoice-a.txt"));
    }

    void file_sorting_keeps_the_selected_document() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        desktop.enable_file_search();
        const auto first = desktop.file("invoice-a.txt", "a");
        const auto second = desktop.file("invoice-b.md", "b");
        service.files->save_files({first, second}, &service,
                                  [](const auto &result) { QCOMPARE(result.added.size(), 2); });
        QTRY_VERIFY(!service.profile_busy());
        auto *input = desktop.window->findChild<QLineEdit *>("search_input");
        auto *view = desktop.window->findChild<SearchResults *>("file_list");
        QVERIFY(input && view);
        view->set_sort_mode(1);
        input->setText("invoice-*");
        QTRY_COMPARE(view->result_count(), 2);
        auto *model = view->model();
        QTRY_COMPARE(model->index(0, 0).data().toString(), QString("invoice-a.txt"));
        view->setCurrentIndex(model->index(0, 0));
        const auto selected = service.selected_file();
        QVERIFY(selected.endsWith("invoice-a.txt"));
        QSignalSpy resets(model, &QAbstractItemModel::modelReset);
        view->set_sort_mode(5);
        QTRY_COMPARE(model->index(0, 0).data().toString(), QString("invoice-b.md"));
        QCOMPARE(service.selected_file(), selected);
        QCOMPARE(view->currentIndex().row(), 1);
        QCOMPARE(resets.size(), 1);
        view->set_sort_mode(1);
        QTRY_COMPARE(view->currentIndex().row(), 0);
        QCOMPARE(service.selected_file(), selected);
        QCOMPARE(resets.size(), 2);
    }

    void folder_browsing_keeps_the_file_selected_after_edits_and_sorting() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        desktop.enable_file_search();
        const auto first = desktop.file("invoice-a.txt", "a");
        const auto second = desktop.file("invoice-b.txt", "b");
        QVERIFY(!first.isEmpty() && !second.isEmpty());
        auto *input = desktop.window->findChild<QLineEdit *>("search_input");
        auto *view = desktop.window->findChild<SearchResults *>("file_list");
        QVERIFY(input && view);
        view->set_sort_mode(1);
        input->setText(QFileInfo(first).absoluteDir().filePath("invoice-"));
        QTRY_COMPARE(view->result_count(), 2);
        auto *model = view->model();
        view->setCurrentIndex(model->index(1, 0));
        QCOMPARE(service.selected_file(), second);
        QSignalSpy resets(model, &QAbstractItemModel::modelReset);
        view->toggle_favorite();
        QTRY_VERIFY(model->index(1, 0).data(LibraryModel::favorite_role).toBool());
        QCOMPARE(service.selected_file(), second);
        QCOMPARE(resets.size(), 1);
        view->set_sort_mode(0);
        QTRY_COMPARE(view->currentIndex().row(), 0);
        QTRY_COMPARE(view->currentIndex().data().toString(), QString("invoice-b.txt"));
        QCOMPARE(service.selected_file(), second);
        QCOMPARE(resets.size(), 2);
        input->setText(first);
        QTRY_COMPARE(service.selected_file(), first);
        QCOMPARE(view->result_count(), 1);
    }

    void file_metadata_edits_keep_the_selected_result() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        desktop.enable_file_search();
        const auto first = desktop.file("invoice-a.txt", "a");
        const auto second = desktop.file("invoice-b.txt", "b");
        service.files->save_files({first, second}, &service,
                                  [](const auto &result) { QCOMPARE(result.added.size(), 2); });
        QTRY_VERIFY(!service.profile_busy());
        auto *input = desktop.window->findChild<QLineEdit *>("search_input");
        auto *view = desktop.window->findChild<SearchResults *>("file_list");
        QVERIFY(input && view);
        view->set_sort_mode(1);
        input->setText("invoice-*");
        QTRY_COMPARE(view->result_count(), 2);
        // Act on the immediate preview before the debounced search returns.
        input->setText("invoice-*.txt");
        QCOMPARE(view->result_count(), 2);
        auto *model = view->model();
        view->setCurrentIndex(model->index(1, 0));
        const auto path = service.selected_file();
        QVERIFY(path.endsWith("invoice-b.txt"));
        QSignalSpy resets(model, &QAbstractItemModel::modelReset);
        view->toggle_favorite();
        QTRY_VERIFY(model->index(1, 0).data(LibraryModel::favorite_role).toBool());
        QCOMPARE(service.selected_file(), path);
        QCOMPARE(resets.size(), 1);
        service.files->update_metadata(path, {"Work"}, true);
        QTRY_COMPARE(model->index(1, 0).data(LibraryModel::tags_role).toStringList(), QStringList{"Work"});
        QCOMPARE(service.selected_file(), path);
        QCOMPARE(resets.size(), 2);
        service.files->configure(file_search_mode::basic, {}, {path});
        QTRY_COMPARE(view->result_count(), 1);
        QVERIFY(service.selected_file().endsWith("invoice-a.txt"));
    }

    void refining_a_file_query_keeps_unchanged_results_actionable() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        desktop.enable_file_search();
        service.set_searching_files(false);
        const auto first = desktop.file("invoice-a.txt", "first");
        const auto second = desktop.file("invoice-b.txt", "second");
        QVERIFY(!first.isEmpty() && !second.isEmpty());
        service.files->save_files({first, second}, &service,
                                  [](const auto &result) { QCOMPARE(result.added.size(), 2); });
        QTRY_VERIFY(!service.profile_busy());
        auto *search = desktop.window->findChild<QLineEdit *>("search_input");
        auto *view = desktop.window->findChild<SearchResults *>("file_list");
        QVERIFY(search && view);
        search->setText("inv");
        service.set_searching_files(true);
        QTRY_COMPARE(view->result_count(), 2);
        view->setCurrentIndex(view->model()->index(1, 0));
        QCOMPARE(QFileInfo(service.selected_file()), QFileInfo(second));
        QSignalSpy resets(view->model(), &QAbstractItemModel::modelReset);
        QTest::keyClick(search, Qt::Key_O);
        QCOMPARE(search->text(), QString("invo"));
        QCOMPARE(view->currentIndex().row(), 0);
        QCOMPARE(QFileInfo(service.selected_file()), QFileInfo(first));
        view->setCurrentIndex(view->model()->index(1, 0));
        QTest::keyClick(search, Qt::Key_Backspace);
        QCOMPARE(view->currentIndex().row(), 0);
        QCOMPARE(QFileInfo(service.selected_file()), QFileInfo(first));
        QCOMPARE(resets.size(), 0);
    }

    void file_results_survive_application_edits_and_recheck_availability() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        desktop.enable_file_search();
        service.set_searching_files(false);
        const auto first = desktop.file("snapshot-first.txt", "first");
        const auto second = desktop.file("snapshot-second.txt", "second");
        QVERIFY(!first.isEmpty() && !second.isEmpty());
        service.files->save_files({first, second}, &service,
                                  [](const auto &result) { QCOMPARE(result.added.size(), 2); });
        QTRY_VERIFY(!service.profile_busy());
        auto *search = desktop.window->findChild<QLineEdit *>("search_input");
        auto *view = desktop.window->findChild<SearchResults *>("file_list");
        QVERIFY(search && view);
        search->setText("snapshot-*.txt");
        service.set_searching_files(true);
        QTRY_COMPARE(view->result_count(), 2);
        view->setCurrentIndex(view->model()->index(1, 0));
        const auto selected = service.selected_file();
        const QPersistentModelIndex row(view->currentIndex());
        QCOMPARE(QFileInfo(selected), QFileInfo(second));

        service.set_searching_files(false);
        app_record record;
        record.name = "Editor";
        record.path = desktop.application_file("editor");
        QVERIFY(service.save_application(record));
        QTRY_COMPARE(service.catalog().applications.size(), 1);
        QVERIFY(row.isValid());
        QVERIFY(QFile::remove(second));
        service.set_searching_files(true);
        QCOMPARE(view->result_count(), 2);
        QCOMPARE(service.selected_file(), selected);
        QCOMPARE(view->currentIndex(), QModelIndex(row));
        QTRY_VERIFY(!view->currentIndex().data(LibraryModel::available_role).toBool());
        QCOMPARE(service.selected_file(), selected);
    }

    void file_inspector_loads_the_latest_type_without_blocking_selection() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        service.navigate("files");
        const auto text = desktop.file("note.txt", "hello");
        const auto table = desktop.file("sheet.csv", "a,b");
        QVERIFY(!text.isEmpty() && !table.isEmpty());
        auto *panel = desktop.window->findChild<QWidget *>("file_details");
        QVERIFY(panel);
        QLabel *type = nullptr;
        for (auto *label : panel->findChildren<QLabel *>())
            if (label->accessibleName() == QCoreApplication::translate("Fora.Deck", "File type"))
                type = label;
        QVERIFY(type);

        QPushButton *open = nullptr;
        for (auto *button : panel->findChildren<QPushButton *>())
            if (button->property("primary").toBool())
                open = button;
        QVERIFY(open);
        service.select_file(text);
        QVERIFY(type->text().isEmpty());
        service.select_file(table);
        service.select_file({});
        service.select_file(table);
        const auto mime = QMimeDatabase{}.mimeTypeForFile(table, QMimeDatabase::MatchExtension);
        QTRY_COMPARE(type->text(), mime.comment().isEmpty() ? mime.name() : mime.comment());
        QCOMPARE(service.selected_file(), table);
        QVERIFY(open->isEnabled());
        QVERIFY(QFile::remove(table));
        QVERIFY(!service.selected_file_available());
        service.select_file({});
        service.select_file(table);
        QTRY_VERIFY(!type->text().isEmpty());
        QVERIFY(!open->isEnabled());
    }

    void saved_files_distinguish_same_names_in_sibling_folders() {
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        desktop.service->navigate("files");
        auto *list = desktop.window->findChild<QTreeWidget *>("my_files_list");
        QVERIFY(list);
        QStandardItemModel model(1, 2);
        model.setData(model.index(0, 0), "project-report-for-december.pdf");
        const auto path = model.index(0, 1);
        const auto render = [&](const QString &folder) {
            const QString full =
                QString("/Shared/Documents").repeated(5) + "/" + folder + "/project-report-for-december.pdf";
            model.setData(path, QDir::toNativeSeparators(full));
            QStyleOptionViewItem option;
            option.initFrom(list);
            option.widget = list;
            option.textElideMode = list->textElideMode();
            option.rect = QRect(0, 0, 180, list->fontMetrics().height() + 16);
            QImage image(option.rect.size(), QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::transparent);
            QPainter painter(&image);
            list->itemDelegateForIndex(path)->paint(&painter, option, path);
            painter.end();
            return image;
        };
        QVERIFY(render("Spring") != render("Autumn"));
    }

    void saved_file_actions_ignore_a_deselected_row() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        const auto path = desktop.file("invoice.txt", "notes");
        QVERIFY(!path.isEmpty());
        service.files->save_files({path}, &service, [](const auto &result) { QCOMPARE(result.added.size(), 1); });
        QTRY_VERIFY(!service.profile_busy());
        service.navigate("files");
        auto *list = desktop.window->findChild<QTreeWidget *>("my_files_list");
        QVERIFY(list);
        QTRY_COMPARE(list->topLevelItemCount(), 1);
        const auto buttons = list->parentWidget()->findChildren<QPushButton *>();
        const auto remove = std::ranges::find_if(buttons, [](const auto *button) {
            return button->text() == QCoreApplication::translate("Fora.Deck", "Remove from My files");
        });
        QVERIFY(remove != buttons.end());
        const auto position = list->visualItemRect(list->topLevelItem(0)).center();
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, position);
        QVERIFY((*remove)->isEnabled());
        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::ControlModifier, position);
        QVERIFY(list->selectedItems().isEmpty());
        (*remove)->click();
        QVERIFY(!service.profile_busy());
        QVERIFY(!(*remove)->isEnabled());
        QVERIFY(service.selected_file().isEmpty());
        QCOMPARE(list->topLevelItemCount(), 1);

        QTest::mouseClick(list->viewport(), Qt::LeftButton, Qt::NoModifier, position);
        QCOMPARE(service.selected_file(), FileManager::saved_path_identity(path));
        (*remove)->click();
        QTRY_COMPARE(list->topLevelItemCount(), 0);
        QVERIFY(!(*remove)->isEnabled());
        QVERIFY(QFileInfo::exists(path));
    }

    void my_files_can_jump_to_the_end_without_measuring_the_whole_list() {
        struct MeasureRows final : QStyledItemDelegate {
            mutable QSet<int> measured;
            QSize sizeHint(const QStyleOptionViewItem &option, const QModelIndex &index) const override {
                measured.insert(index.row());
                return QStyledItemDelegate::sizeHint(option, index);
            }
        };
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        QStringList paths;
        for (int i = 0; i < 128; ++i)
            paths.append(desktop.file(QString("note-%1.txt").arg(i, 3, 10, QChar('0')), "a"));
        service.files->save_files(paths, &service, [](const auto &result) { QCOMPARE(result.added.size(), 128); });
        QTRY_VERIFY(!service.profile_busy());
        auto *list = desktop.window->findChild<QTreeWidget *>("my_files_list");
        QVERIFY(list);
        auto *probe = new MeasureRows;
        probe->setParent(list);
        list->setItemDelegate(probe);
        service.navigate("files");
        QTRY_COMPARE(list->topLevelItemCount(), paths.size());
        list->setFocus();
        QTest::keyClick(list, Qt::Key_End);
        QVERIFY(list->currentItem());
        QCOMPARE(list->currentItem()->text(0), QString("note-127.txt"));
        QVERIFY(list->viewport()->rect().intersects(list->visualItemRect(list->currentItem())));
        QVERIFY(probe->measured.size() < paths.size());
    }

    void saved_file_availability_follows_an_index_refresh() {
        QTemporaryDir source(QDir::current().absoluteFilePath("saved-source-XXXXXX"));
        QVERIFY(source.isValid());
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        const auto path = source.filePath("report.txt");
        const auto moved = source.filePath("moved-report.txt");
        QVERIFY(QFile(path).open(QIODevice::WriteOnly));
        QSignalSpy scans(service.files, &FileManager::index_refreshed);
        desktop.index_fixture(source.path());
        QTRY_VERIFY(!scans.isEmpty());
        service.files->set_saved(path, true);
        QTRY_VERIFY(!service.profile_busy());
        service.navigate("files");
        auto *list = desktop.window->findChild<QTreeWidget *>("my_files_list");
        QVERIFY(list);
        QTRY_COMPARE(list->topLevelItemCount(), 1);
        list->setCurrentItem(list->topLevelItem(0));
        const auto selected = FileManager::saved_path_identity(path);
        QCOMPARE(service.selected_file(), selected);
        const auto available = [list] {
            return list->model()->index(0, 0).data(LibraryModel::available_role).toBool();
        };
        QVERIFY(available());
        const QPersistentModelIndex current(list->currentIndex());
        QVERIFY(QFile::rename(path, moved));
        service.files->rescan();
        QTRY_VERIFY(!available());
        QCOMPARE(list->topLevelItemCount(), 1);
        QVERIFY(list->topLevelItem(0)->text(0).contains(QCoreApplication::translate("Fora.Deck", "Unavailable")));
        QCOMPARE(service.selected_file(), selected);
        QVERIFY(QFile::rename(moved, path));
        service.files->rescan();
        QTRY_VERIFY(available());
        QCOMPARE(list->topLevelItem(0)->text(0), QString("report.txt"));
        QCOMPARE(service.selected_file(), selected);
        QVERIFY(current.isValid());
        QCOMPARE(current, list->currentIndex());
    }

    void saved_files_publish_one_batch_and_keep_unchanged_rows() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        const auto first = desktop.file("archive-a.txt", "a");
        const auto second = desktop.file("archive-b.txt", "b");
        const auto third = desktop.file("archive-c.txt", "c");
        QVERIFY(!first.isEmpty() && !second.isEmpty() && !third.isEmpty());
        service.files->save_files({first, second, third}, &service,
                                  [](const auto &result) { QCOMPARE(result.added.size(), 3); });
        QTRY_VERIFY(!service.profile_busy());
        service.record_file_use(third);
        QTRY_VERIFY(service.catalog().file_usage.contains(normalized_path(third)));
        auto *list = desktop.window->findChild<QTreeWidget *>("my_files_list");
        QVERIFY(list);
        QSignalSpy inserts(list->model(), &QAbstractItemModel::rowsInserted);
        service.navigate("files");
        QTRY_COMPARE(list->topLevelItemCount(), 3);
        QCOMPARE(inserts.size(), 1);
        QCOMPARE(list->topLevelItem(0)->text(0), QString("archive-c.txt"));
        list->setCurrentItem(list->topLevelItem(1));
        const auto selected = service.selected_file();
        QCOMPARE(selected, FileManager::saved_path_identity(first));
        const QPersistentModelIndex row(list->currentIndex());

        service.navigate("library");
        service.navigate("files");
        bool refreshed = false;
        QObject receiver;
        service.files->saved_files(&receiver, [&](const auto &) { refreshed = true; });
        QTRY_VERIFY(refreshed);
        QVERIFY(row.isValid());
        QCOMPARE(inserts.size(), 1);
        QCOMPARE(service.selected_file(), selected);

        service.navigate("library");
        QVERIFY(QFile::remove(second));
        service.navigate("files");
        QTRY_VERIFY(list->topLevelItem(2)->text(0).contains(QCoreApplication::translate("Fora.Deck", "Unavailable")));
        service.clear_history();
        QTRY_COMPARE(list->topLevelItem(0)->text(0), QString("archive-a.txt"));
    }

    void file_limit_applies_on_save_and_results_survive_a_tab_switch() {
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        QStringList paths;
        for (int index = 0; index < 4; ++index) {
            const auto path = desktop.file(QString("limit-fixture-%1.txt").arg(index), "notes");
            QVERIFY(!path.isEmpty());
            paths.append(path);
        }
        QStringList exclusions;
        for (const auto location :
             {QStandardPaths::DesktopLocation, QStandardPaths::DocumentsLocation, QStandardPaths::DownloadLocation})
            exclusions.append(QStandardPaths::writableLocation(location));
        desktop.service->settings.setValue("files/mode", "basic");
        desktop.service->settings.setValue("files/roots", QStringList{});
        desktop.service->settings.setValue("files/exclusions", exclusions);
        desktop.service->files->configure(file_search_mode::basic, {}, exclusions);
        bool saved = false;
        QObject receiver;
        desktop.service->files->save_files(
            paths, &receiver, [&](const file_save_result &result) { saved = result.added.size() == paths.size(); });
        QTRY_VERIFY(saved);

        auto *search = desktop.window->findChild<QLineEdit *>("search_input");
        auto *group = desktop.window->findChild<QWidget *>("file_search_switch");
        auto *view = desktop.window->findChild<SearchResults *>("file_list");
        QVERIFY(search && group && view);
        auto *files = group->findChild<QPushButton *>("search_files");
        auto *applications = group->findChild<QPushButton *>("search_applications");
        QVERIFY(files && applications);
        search->setText("limit-fixture-*.txt");
        files->click();
        QTRY_COMPARE(view->result_count(), 4);
        applications->click();
        files->click();
        QCOMPARE(view->result_count(), 4);
        QVERIFY(view->currentIndex().isValid());

        for (const auto action : {QDialogButtonBox::Cancel, QDialogButtonBox::Save}) {
            desktop.trigger("settings");
            auto *dialog = desktop.window->findChild<QDialog *>("settings");
            QVERIFY(dialog);
            auto *section = dialog->findChild<QAbstractButton *>("settings_files_category");
            QVERIFY(section);
            section->click();
            auto *preset = dialog->findChild<QComboBox *>("file_result_limit_preset");
            auto *manual = dialog->findChild<QSpinBox *>("file_result_limit");
            QVERIFY(preset && manual);
            QCOMPARE(preset->currentData().toInt(), 200);
            preset->setCurrentIndex(preset->findData(500));
            QCOMPARE(manual->value(), 500);
            QVERIFY(manual->isHidden());
            preset->setCurrentIndex(preset->findData(0));
            QVERIFY(manual->isVisible());
            manual->setValue(2);
            dialog->findChild<QDialogButtonBox *>()->button(action)->click();
            QTRY_VERIFY(!desktop.window->findChild<QDialog *>("settings"));
            QTRY_COMPARE(view->result_count(), action == QDialogButtonBox::Save ? 2 : 4);
        }
        desktop.trigger("settings");
        auto *dialog = desktop.window->findChild<QDialog *>("settings");
        QVERIFY(dialog);
        auto *files_category = dialog->findChild<QAbstractButton *>("settings_files_category");
        QVERIFY(files_category);
        files_category->click();
        auto *preset = dialog->findChild<QComboBox *>("file_result_limit_preset");
        auto *manual = dialog->findChild<QSpinBox *>("file_result_limit");
        QVERIFY(preset && manual);
        QCOMPARE(preset->currentData().toInt(), 0);
        QCOMPARE(manual->value(), 2);
        dialog->reject();
    }

    void quit_waits_for_profile_restore() {
        const auto old_version = QCoreApplication::applicationVersion();
        const auto restore_version = qScopeGuard([&] { QCoreApplication::setApplicationVersion(old_version); });
        QCoreApplication::setApplicationVersion("1.2.3");
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        const auto saved = desktop.file("note.txt", "notes");
        QVERIFY(!saved.isEmpty());
        service.files->set_saved(saved, true);
        QTRY_VERIFY(!service.profile_busy());
        QTemporaryDir directory;
        const auto path = directory.filePath("backup.foradeckprofile");
        QVERIFY(service.backup_profile(path));
        QTRY_VERIFY(!service.profile_busy() && QFile::exists(path));
        service.files->set_saved(saved, false);
        QTRY_VERIFY(!service.profile_busy());
        QVERIFY(service.files->persisted_saved_paths().isEmpty());

        QVERIFY(service.restore_profile(path, ProfileBackup::inspect(path).fingerprint));
        desktop.trigger("quit");
        QVERIFY(desktop.window->isVisible());
        QTRY_VERIFY(!desktop.window->isVisible());
        QVERIFY(service.restart_required());
        desktop.reopen();
        QTRY_VERIFY(desktop.service->is_ready());
        QCOMPARE(desktop.service->files->persisted_saved_paths(), QStringList{FileManager::saved_path_identity(saved)});
    }

    void reset_discovery_exclusions_waits_for_profile() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        desktop.trigger("settings");
        auto *dialog = desktop.window->findChild<QDialog *>("settings");
        QVERIFY(dialog);
        auto *category = dialog->findChild<QPushButton *>("settings_library_category");
        QVERIFY(category);
        category->click();
        const auto controls = dialog->findChildren<QPushButton *>();
        const auto reset = std::ranges::find(controls, QString("Reset discovery exclusions"), &QPushButton::text);
        QVERIFY(reset != controls.end());
        QVERIFY((*reset)->isEnabled());

        const auto file = desktop.file("busy.txt", "test file");
        QVERIFY(!file.isEmpty());
        service.files->set_saved(file, true);
        QVERIFY(service.profile_busy());
        QVERIFY(!(*reset)->isEnabled());
        QTRY_VERIFY(!service.profile_busy());
        QVERIFY((*reset)->isEnabled());
    }

    void reset_discovery_exclusions_reports_save_failure() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        const auto key = QStringLiteral("sources/dismissed_targets");
        const QStringList previous{"previously dismissed application"};
        service.settings.setValue(key, previous);
        service.settings.sync();
        QCOMPARE(service.settings.status(), QSettings::NoError);
        const auto path = service.settings.fileName();
        const auto backup = path + ".fixture";
        QVERIFY(QFile::rename(path, backup));
        const auto restore_file = qScopeGuard([&] {
            QDir().rmdir(path);
            QFile::rename(backup, path);
        });
        QVERIFY(QDir().mkdir(path));

        QSignalSpy messages(&service, &DesktopService::message);
        service.clear_discovery_exclusions();
        QVERIFY(service.settings.status() != QSettings::NoError);
        QCOMPARE(messages.size(), 1);
        QCOMPARE(messages.first().first().toString(), QString("Could not save discovery exclusions."));
        QCOMPARE(service.settings.value(key).toStringList(), previous);
    }

    void profile_restore_keeps_restart_in_view() {
        const auto old_version = QCoreApplication::applicationVersion();
        const auto restore_version = qScopeGuard([&] { QCoreApplication::setApplicationVersion(old_version); });
        QCoreApplication::setApplicationVersion("1.2.3");
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        desktop.trigger("settings");
        auto *dialog = desktop.window->findChild<QDialog *>("settings");
        QVERIFY(dialog);
        auto *profile = dialog->findChild<QPushButton *>("settings_profile_category");
        auto *buttons = dialog->findChild<QDialogButtonBox *>("settings_buttons");
        QVERIFY(profile && buttons);
        profile->click();
        QTemporaryDir destination;
        QVERIFY(destination.isValid());
        const auto path = destination.filePath("backup.foradeckprofile");
        QVERIFY(desktop.service->backup_profile(path));
        QTRY_VERIFY(!desktop.service->profile_busy() && QFile::exists(path));
        QVERIFY(desktop.service->restore_profile(path, ProfileBackup::inspect(path).fingerprint));
        QTRY_VERIFY(desktop.service->restart_required() && !desktop.service->profile_busy());
        auto *restart = dialog->findChild<QPushButton *>("restart_profile");
        QVERIFY(restart && restart->isEnabled() && restart->isVisible());
        QVERIFY(!buttons->button(QDialogButtonBox::Save)->isVisible());
        for (const auto size : {dialog->size(), dialog->minimumSize()}) {
            dialog->resize(size);
            QCoreApplication::processEvents();
            QVERIFY(dialog->rect().contains(QRect(restart->mapTo(dialog, QPoint()), restart->size())));
            QCOMPARE(restart->visibleRegion().boundingRect(), restart->rect());
            QVERIFY(restart->width() >= restart->minimumSizeHint().width());
            capture_widget(dialog, "restore-" + QString::number(size.width()) + ".png");
        }
    }

    void editors_report_record_saved_when_shortcut_fails_data() {
        QTest::addColumn<bool>("scenario");
        QTest::newRow("application") << false;
        QTest::newRow("scenario") << true;
    }

    void editors_report_record_saved_when_shortcut_fails() {
#if !defined(Q_OS_LINUX)
        QSKIP("The fixture depends on Linux rejecting X11 hotkeys without a display.");
#else
        if (QGuiApplication::platformName() != "offscreen" || qEnvironmentVariableIsSet("DISPLAY") ||
            qEnvironmentVariableIsSet("WAYLAND_DISPLAY") || qEnvironmentVariableIsSet("WAYLAND_SOCKET") ||
            qEnvironmentVariable("XDG_SESSION_TYPE") == "wayland")
            QSKIP("This fixture must not register shortcuts on a desktop session.");
        QFETCH(bool, scenario);
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        app_record record;
        record.name = "Program";
        record.path = desktop.application_file("shortcut-test");
        QVERIFY(!record.path.isEmpty());
        QVERIFY(service.save_application(record));
        QTRY_COMPARE(service.catalog().applications.size(), 1);
        const auto id = service.catalog().applications.front().id;
        service.select(id);
        desktop.trigger(scenario ? "add_scenario" : "edit_application");
        auto *dialog = desktop.window->findChild<QDialog *>(scenario ? "scenario_editor" : "application_editor");
        QVERIFY(dialog);
        if (scenario) {
            const auto buttons = dialog->findChildren<QPushButton *>();
            const auto add = std::ranges::find(buttons, QString("+ Add application"), &QPushButton::text);
            QVERIFY(add != buttons.end());
            (*add)->click();
        }
        auto *name = scenario ? dialog->findChild<QLineEdit *>() : dialog->findChild<QLineEdit *>("application_name");
        QVERIFY(name);
        name->setText("Saved despite shortcut failure");
        auto *shortcut = dialog->findChild<QKeySequenceEdit *>(scenario ? "scenario_hotkey" : "application_hotkey");
        QVERIFY(shortcut);
        shortcut->setKeySequence(QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_F7));
        auto *save = dialog->findChild<QDialogButtonBox *>()->button(QDialogButtonBox::Save);
        QVERIFY(save && save->isEnabled());
        save->click();
        QTRY_VERIFY(save->isEnabled());
        QVERIFY(dialog->isVisible());
        if (scenario) {
            QCOMPARE(service.catalog().scenarios.size(), 1);
            QCOMPARE(service.catalog().scenarios.front().name, QString("Saved despite shortcut failure"));
        } else {
            QCOMPARE(service.model.find(id)->name, QString("Saved despite shortcut failure"));
        }
        QVERIFY(service.catalog().target_shortcuts.isEmpty());
        const auto labels = dialog->findChildren<QLabel *>();
        const auto error = std::ranges::find_if(labels, [](const auto *label) {
            return label->isVisible() &&
                   (label->text().contains("Could not connect to the X11 server for the global shortcut.") ||
                    label->text().contains("The global shortcut requires an X11-enabled build."));
        });
        QVERIFY(error != labels.end());
        QVERIFY((*error)->text().contains(scenario ? "Scenario saved." : "Application saved."));
#endif
    }

    void library_controls_remain_reachable_with_large_text() {
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        desktop.service->settings.setValue("appearance/text_scale", 200);
        desktop.reopen();
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        desktop.window->resize(960, 640);
        desktop.window->activateWindow();
        desktop.enable_file_search();
        service.set_searching_files(false);
        app_record record;
        record.name = "Editor";
        record.path = desktop.application_file("editor");
        QVERIFY(service.save_application(record));
        QTRY_COMPARE(service.catalog().applications.size(), 1);
        auto *menu = desktop.window->findChild<QPushButton *>("library_actions");
        QVERIFY(menu);
        menu->setFocus(Qt::TabFocusReason);
        QTRY_VERIFY(menu->hasFocus());
        QVERIFY(menu->visibleRegion().contains(menu->rect().center()));

        const auto first = desktop.file("layout-1.txt", "one");
        const auto second = desktop.file("layout-2.txt", "two");
        service.files->save_files({first, second}, &service,
                                  [](const auto &result) { QCOMPARE(result.added.size(), 2); });
        QTRY_VERIFY(!service.profile_busy());
        auto *search = desktop.window->findChild<QLineEdit *>("search_input");
        auto *list = desktop.window->findChild<SearchResults *>("file_list");
        QVERIFY(search && list);
        search->setText("layout-?.txt");
        service.set_searching_files(true);
        QTRY_COMPARE(list->result_count(), 2);
        search->setFocus();
        QTest::keyClick(search, Qt::Key_Down);
        QTRY_COMPARE(list->currentIndex().row(), 1);
        const auto row = list->visualRect(list->currentIndex());
        QVERIFY(list->viewport()->visibleRegion().contains(row.center()));

        service.navigate("files");
        auto *saved = desktop.window->findChild<QTreeWidget *>("my_files_list");
        QVERIFY(saved);
        QTRY_COMPARE(saved->topLevelItemCount(), 2);
        saved->setCurrentItem(saved->topLevelItem(0));
        const auto buttons = saved->parentWidget()->findChildren<QPushButton *>();
        const auto remove = std::ranges::find_if(buttons, [](const auto *button) {
            return button->text() == QCoreApplication::translate("Fora.Deck", "Remove from My files");
        });
        QVERIFY(remove != buttons.end());
        (*remove)->setFocus(Qt::TabFocusReason);
        QTRY_VERIFY((*remove)->hasFocus());
        QVERIFY((*remove)->visibleRegion().contains((*remove)->rect().center()));
    }

    void file_cards_distinguish_same_names_in_sibling_folders() {
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        desktop.enable_file_search();
        auto *cards = desktop.window->findChild<QListView *>("file_cards");
        QVERIFY(cards);
        QStandardItemModel model(1, 5);
        const auto file = model.index(0, 0);
        model.setData(file, "invoice.txt");
        model.setData(file, true, LibraryModel::available_role);
        const auto render = [&](const QString &folder) {
            model.setData(model.index(0, 4), QString("/Shared/Documents/").repeated(8) + folder);
            QStyleOptionViewItem option;
            option.initFrom(cards);
            option.widget = cards;
            const auto &settings = desktop.service->settings;
            option.rect = QRect(0, 0, appearance::scaled(settings, 240), appearance::scaled(settings, 184));
            QImage image(option.rect.size(), QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::transparent);
            QPainter painter(&image);
            cards->itemDelegate()->paint(&painter, option, file);
            painter.end();
            return image;
        };
        QVERIFY(render("Spring") != render("Autumn"));
    }

    void library_cards_fit_the_viewport_after_resizing() {
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        desktop.service->settings.setValue("appearance/text_scale", 200);
        desktop.service->settings.setValue("library/view", 1);
        desktop.service->settings.setValue("files/view", 1);
        desktop.reopen();
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        desktop.window->resize(1440, 900);
        const auto check = [&](const char *name) {
            auto *cards = desktop.window->findChild<QListView *>(name);
            QVERIFY2(cards, name);
            QTRY_VERIFY2(cards->isVisible(), name);
            QTRY_COMPARE(cards->model()->rowCount(), 1);
            const auto card = [&] { return cards->visualRect(cards->model()->index(0, 0)); };
            QTRY_VERIFY(!card().isEmpty());
            const int wide = card().width();
            desktop.window->resize(960, 900);
            QTRY_VERIFY(card().width() > 0 && card().width() <= cards->viewport()->width());
            desktop.window->resize(1440, 900);
            QTRY_COMPARE(card().width(), wide);
        };
        app_record record;
        record.name = "Editor";
        record.path = desktop.application_file("editor");
        QVERIFY(service.save_application(record));
        QTRY_COMPARE(service.catalog().applications.size(), 1);
        check("application_cards");

        desktop.enable_file_search();
        const auto file = desktop.file("review-card.txt", "notes");
        service.files->save_files({file}, &service, [](const auto &result) { QCOMPARE(result.added.size(), 1); });
        QTRY_VERIFY(!service.profile_busy());
        auto *search = desktop.window->findChild<QLineEdit *>("search_input");
        QVERIFY(search);
        search->setText("review-card");
        check("file_cards");
    }

    void library_views_expose_their_names_to_screen_readers() {
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        const auto check = [&](const char *name, const QString &title) {
            const auto *view = desktop.window->findChild<QAbstractItemView *>(name);
            QVERIFY(view);
            QCOMPARE(view->accessibleName(), title);
        };
        const auto apps = QCoreApplication::translate("Fora.Deck", "Applications");
        const auto files = QCoreApplication::translate("Fora.Deck", "Files");
        check("application_list", apps);
        check("application_cards", apps);
        check("file_list", files);
        check("file_cards", files);
        check("tag_list", QCoreApplication::translate("Fora.Deck", "My tags"));
    }

    void default_navigation_fits_localized_labels() {
        class RussianNavigation final : public QTranslator {
        public:
            bool isEmpty() const override { return false; }
            QString translate(const char *context, const char *source, const char *, int) const override {
                if (qstrcmp(context, "Workspaces") == 0 && qstrcmp(source, "Workspaces") == 0)
                    return QStringLiteral("Рабочие пространства");
                if (qstrcmp(context, "Fora.Deck") == 0 && qstrcmp(source, "Library") == 0)
                    return QStringLiteral("Библиотека");
                if (qstrcmp(context, "Fora.Deck") == 0 && qstrcmp(source, "Files") == 0)
                    return QStringLiteral("Файлы");
                if (qstrcmp(context, "Fora.Deck") == 0 && qstrcmp(source, "Take a quick tour") == 0)
                    return QStringLiteral("Пройти обучение");
                return {};
            }
        } translator;
        qApp->installTranslator(&translator);
        const auto restore_translation = qScopeGuard([&] { qApp->removeTranslator(&translator); });
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        desktop.service->settings.setValue("appearance/text_scale", 100);
        desktop.service->settings.remove("window/navigation_width");
        emit desktop.service->appearance_changed();
        desktop.window->resize(1430, 850);
        auto *splitter = desktop.window->findChild<QSplitter *>("library_splitter");
        QVERIFY(splitter);
        auto *navigation = qobject_cast<QScrollArea *>(splitter->widget(0));
        QVERIFY(navigation);
        const auto buttons = navigation->widget()->findChildren<QPushButton *>();
        const auto workspaces = std::ranges::find_if(buttons, [](const auto *button) {
            return button->property("navigation_section").toString() == "workspaces";
        });
        QVERIFY(workspaces != buttons.end());
        const auto tutorial = std::ranges::find(buttons, QString("Пройти обучение"), &QPushButton::text);
        QVERIFY(tutorial != buttons.end());
        QCOMPARE((*workspaces)->text(), QString("Рабочие пространства"));
        QTRY_COMPARE(navigation->horizontalScrollBar()->maximum(), 0);
        QTRY_COMPARE(navigation->verticalScrollBar()->maximum(), 0);
        for (auto *button : {*workspaces, *tutorial}) {
            QVERIFY(button->width() >= button->sizeHint().width());
            QVERIFY(navigation->viewport()->rect().contains(
                QRect(button->mapTo(navigation->viewport(), QPoint{}), button->size())));
        }

        for (const int scale : {100, 150, 200}) {
            desktop.service->settings.setValue("appearance/text_scale", scale);
            emit desktop.service->appearance_changed();
            desktop.window->resize(960, 640);
            desktop.service->navigate("files");
            QTRY_COMPARE_WITH_TIMEOUT(navigation->horizontalScrollBar()->maximum(), 0, 1000);
            for (auto *button : {*workspaces, *tutorial})
                QVERIFY(button->width() >= button->sizeHint().width());
            desktop.service->navigate("library");
        }

        desktop.service->settings.setValue("appearance/text_scale", 100);
        desktop.service->settings.setValue("window/navigation_width", 270);
        emit desktop.service->appearance_changed();
        QTRY_COMPARE(navigation->width(), 270);
        const auto library = std::ranges::find_if(
            buttons, [](const auto *button) { return button->property("navigation_section").toString() == "library"; });
        QVERIFY(library != buttons.end());
        desktop.enable_file_search();
        QTRY_COMPARE((*library)->text(), QString("Файлы"));
        QCOMPARE((*library)->toolTip(), (*library)->text());
        desktop.service->set_searching_files(false);
        QTRY_COMPARE((*library)->text(), QString("Библиотека"));
        QCOMPARE((*library)->toolTip(), (*library)->text());
        for (const int scale : {100, 150, 200}) {
            desktop.window->resize(1600, 850);
            desktop.service->settings.setValue("appearance/text_scale", scale);
            emit desktop.service->appearance_changed();
            QTRY_COMPARE(navigation->width(), appearance::scaled(desktop.service->settings, 270));
            desktop.window->resize(1010, 690);
            for (auto *button : {*workspaces, *library}) {
                QCOMPARE(button->toolTip(), button->text());
                button->setFocus(Qt::TabFocusReason);
                QTest::keyClick(button, Qt::Key_Space);
                QTRY_COMPARE(desktop.service->section(), button->property("navigation_section").toString());
                QCOMPARE(desktop.service->settings.value("window/navigation_width").toInt(), 270);
            }
        }
    }

    void shortcut_tables_load_only_when_needed_and_follow_hidden_edits() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        for (const auto &name : {QString("First"), QString("Second")}) {
            app_record record;
            record.name = name;
            record.path = desktop.application_file(name);
            QVERIFY(!record.path.isEmpty());
            QVERIFY(service.save_application(record));
            QTRY_VERIFY(!service.profile_busy());
        }
        QTRY_COMPARE(service.catalog().applications.size(), 2);
        desktop.trigger("settings");
        auto *dialog = desktop.window->findChild<QDialog *>("settings");
        QVERIFY(dialog);
        auto *category = dialog->findChild<QAbstractButton *>("settings_hotkeys_category");
        QVERIFY(category);
        category->click();
        auto *tabs = dialog->findChild<QTabBar *>("shortcut_tabs");
        auto *pages = dialog->findChild<QStackedWidget *>("shortcut_pages");
        QVERIFY(tabs && pages && pages->count() == 5);
        auto *targets = pages->widget(3)->findChild<QTreeWidget *>();
        QVERIFY(targets);
        QCOMPARE(targets->topLevelItemCount(), 0);
        QSignalSpy inserts(targets->model(), &QAbstractItemModel::rowsInserted);
        tabs->setCurrentIndex(3);
        QCOMPARE(targets->topLevelItemCount(), 2);
        QCOMPARE(inserts.size(), 1);
        targets->setCurrentItem(targets->topLevelItem(1));
        QPersistentModelIndex current(targets->currentIndex());
        const auto id = current.data(Qt::UserRole).toLongLong();
        tabs->setCurrentIndex(4);
        tabs->setCurrentIndex(3);
        QVERIFY(current.isValid());
        QCOMPARE(targets->currentIndex(), QModelIndex(current));
        tabs->setCurrentIndex(0);
        QVERIFY(service.model.find(id));
        auto renamed = *service.model.find(id);
        renamed.name = "Renamed";
        QVERIFY(service.save_application(renamed));
        QTRY_COMPARE(service.model.find(id)->name, renamed.name);
        QCOMPARE(inserts.size(), 1);
        tabs->setCurrentIndex(3);
        QCOMPARE(inserts.size(), 2);
        QCOMPARE(targets->currentIndex().data(Qt::UserRole).toLongLong(), id);
        QCOMPARE(targets->currentIndex().data().toString(), renamed.name);
    }

    void activity_page_and_running_application_charts() {
        QTranslator translator;
        if (qEnvironmentVariableIsSet("FORADECK_TEST_TRANSLATION")) {
            QVERIFY(translator.load(qEnvironmentVariable("FORADECK_TEST_TRANSLATION")));
            qApp->installTranslator(&translator);
        }
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        app_record record;
        record.name = "Studio Example";
        record.path = QCoreApplication::applicationFilePath();
        QVERIFY(service.save_application(record));
        QTRY_COMPARE(service.model.rowCount(), 1);
        QTRY_VERIFY(service.model.at(0).running);
        desktop.window->resize(1440, 900);
        service.select(service.model.at(0).id);
        auto *details = desktop.window->findChild<QScrollArea *>("details");
        QVERIFY(details);
        auto *cpu = details->findChild<QAbstractButton *>("application_cpu_chart");
        auto *memory = details->findChild<QAbstractButton *>("application_memory_chart");
        QVERIFY(cpu && memory);
        QTRY_VERIFY(cpu->isVisible() && memory->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(!cpu->accessibleName().contains(QStringLiteral("—")), 8000);
        QVERIFY(!memory->accessibleName().contains(QStringLiteral("—")));
        QVERIFY(cpu->geometry().bottom() < memory->geometry().top());
        if (qEnvironmentVariableIsSet("FORADECK_TEST_CAPTURES")) {
            QSignalSpy ticks(&service, &DesktopService::processes_sampled);
            QTRY_VERIFY_WITH_TIMEOUT(ticks.size() >= 3, 11000);
        }
        capture_widget(details, "application-usage.png");
        cpu->setFocus();
        QTest::keyClick(cpu, Qt::Key_Return);
        QVERIFY(cpu->isChecked() && !memory->isVisible());
        QTRY_COMPARE(cpu->height(), cpu->sizeHint().height());
        QTRY_VERIFY(cpu->parentWidget()->rect().contains(cpu->geometry()));
        capture_widget(details, "application-cpu-expanded.png");
        QTest::keyClick(cpu, Qt::Key_Space);
        QVERIFY(!cpu->isChecked() && memory->isVisible());
        auto *nav = desktop.window->findChild<QScrollArea *>("navigation");
        QVERIFY(nav);
        QStringList sections;
        QPushButton *activity = nullptr;
        for (auto *button : nav->widget()->findChildren<QPushButton *>(QString{}, Qt::FindDirectChildrenOnly)) {
            const auto section = button->property("navigation_section").toString();
            if (!section.isEmpty())
                sections.append(section);
            if (section == "system_monitor")
                activity = button;
        }
        QVERIFY(activity);
        QCOMPARE(sections.count("system_monitor"), 1);
        QCOMPARE(sections.indexOf("system_monitor"), sections.indexOf("running") + 1);
        QTest::keyClick(activity, Qt::Key_Space);
        auto *page = desktop.window->findChild<QWidget *>("system_monitor");
        QVERIFY(page && !page->isWindow() && page->window() == desktop.window.get());
        QTRY_VERIFY(page->isVisible() && activity->isChecked() && !details->isVisible());
        QVERIFY(!desktop.window->findChild<QLineEdit *>("search_input")->isVisible());
        auto *filter = page->findChild<QLineEdit *>("monitor_filter");
        auto *tree = page->findChild<QTreeWidget *>("monitor_table");
        auto *usage = page->findChild<QAbstractButton *>("monitor_cpu_chart");
        auto *ram = page->findChild<QAbstractButton *>("monitor_memory_chart");
        auto *history = page->findChild<QComboBox *>("monitor_history");
        auto *timeline = page->findChild<QSlider *>();
        QVERIFY(filter && tree && usage && ram && history && timeline);
        const auto five = history->findData(5);
        QVERIFY(five >= 0);
        emit history->activated(five);
        desktop.trigger("focus_search");
        QTRY_VERIFY(filter->hasFocus());
        filter->setText(QFileInfo(record.path).fileName());
        QTRY_VERIFY(tree->topLevelItemCount() > 0);
        QCOMPARE(tree->topLevelItem(0)->text(0), record.name);
        QVERIFY(!tree->topLevelItem(0)->icon(0).isNull());
        filter->setText(record.name);
        QTRY_VERIFY_WITH_TIMEOUT(usage->accessibleName().contains('%'), 8000);
        QCOMPARE(tree->topLevelItemCount(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(timeline->maximum() >= 2, 8000);
        if (qEnvironmentVariableIsSet("FORADECK_TEST_CAPTURES"))
            QTRY_VERIFY_WITH_TIMEOUT(timeline->maximum() >= 6, 15000);
        QVERIFY(usage->isVisible() && ram->isVisible());
        QVERIFY(!usage->geometry().intersects(ram->geometry()));
        capture_widget(desktop.window.get(), "system-activity.png");
        timeline->setValue(0);
        QCOMPARE(tree->topLevelItemCount(), 1);
        QVERIFY(tree->topLevelItem(0)->text(0).contains(record.name));
        QCOMPARE(tree->topLevelItem(0)->childCount(), 0);
        timeline->setValue(timeline->maximum());
        desktop.window->resize(960, 640);
        QCoreApplication::processEvents();
        QVERIFY(!usage->geometry().intersects(ram->geometry()));
        capture_widget(desktop.window.get(), "system-activity-narrow.png");
        QTest::mouseClick(ram, Qt::LeftButton);
        QTRY_VERIFY(ram->isChecked() && !usage->isVisible());
        QTRY_COMPARE(ram->width(), ram->parentWidget()->width());
        QTRY_COMPARE(ram->height(), ram->sizeHint().height());
        QTRY_VERIFY(ram->parentWidget()->rect().contains(ram->geometry()));
        capture_widget(desktop.window.get(), "system-memory-expanded.png");
        QTest::keyClick(ram, Qt::Key_Space);
        QTRY_VERIFY(!ram->isChecked() && usage->isVisible());
        service.navigate("library");
        QTRY_VERIFY(!page->isVisible());
        desktop.window->hide();
        desktop.trigger("system_monitor");
        QTRY_VERIFY(desktop.window->isVisible() && page->isVisible());
        QVERIFY(!desktop.window->findChild<QDialog *>("system_monitor"));
        desktop.window->resize(1440, 900);
        service.navigate("library");
        service.select(service.model.at(0).id);
        service.settings.setValue("monitoring/cpu", false);
        emit service.appearance_changed();
        QTRY_VERIFY(!cpu->isVisible() && memory->isVisible());
        service.settings.setValue("monitoring/memory", false);
        emit service.appearance_changed();
        QTRY_VERIFY(!memory->isVisible());
    }

    void protected_ai_preferences_and_activity_button() {
        QTranslator translator;
        if (qEnvironmentVariableIsSet("FORADECK_TEST_TRANSLATION")) {
            QVERIFY(translator.load(qEnvironmentVariable("FORADECK_TEST_TRANSLATION")));
            qApp->installTranslator(&translator);
        }
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        service.complete_first_run();
        service.complete_onboarding();
        QTRY_VERIFY(!service.saving_catalog());
        desktop.trigger("ai_settings");
        auto *dialog = desktop.window->findChild<QDialog *>("settings");
        QVERIFY(dialog);
        auto *page = dialog->findChild<QWidget *>("settings_ai");
        QVERIFY(page && page->isVisible());
        QVERIFY(page->property("foradeckPluginProtected").toBool());
        auto *master = page->findChild<QCheckBox *>("ai_enabled");
        auto *cloud = page->findChild<QCheckBox *>("ai_cloud");
        auto *external = page->findChild<QCheckBox *>("ai_mcp");
        auto *tabs = page->findChild<QTabBar *>("application_options_tabs");
        auto *model = page->findChild<QLineEdit *>("ai_model");
        auto *models = page->findChild<QComboBox *>("ai_models");
        auto *presets = page->findChild<QComboBox *>("ai_cloud_access");
        auto *advanced = page->findChild<QPushButton *>("ai_advanced");
        auto *secret = page->findChild<QLineEdit *>("ai_key");
        auto *grants = page->findChild<QTreeWidget *>("ai_permissions");
        auto *buttons = dialog->findChild<QDialogButtonBox *>("settings_buttons");
        QVERIFY(master && cloud && external && tabs && model && secret && grants && buttons && models && presets &&
                advanced);
        QVERIFY(!master->isChecked() && !cloud->isChecked());
        QVERIFY(!tabs->isVisible());
        auto *intro = page->findChild<QLabel *>("ai_intro");
        QVERIFY(intro && intro->isVisible());
        QCoreApplication::processEvents();
        capture_widget(dialog, "ai-off.png");
        const auto gap = master->geometry().top() - intro->geometry().bottom();
        QVERIFY2(gap > 0 && gap < 3 * master->fontMetrics().height(), qPrintable(QString::number(gap)));
        QCOMPARE(tabs->count(), 6);
        QTest::keyClick(master, Qt::Key_Space);
        QTest::keyClick(cloud, Qt::Key_Space);
        QVERIFY(master->isChecked() && cloud->isChecked());
        QVERIFY(tabs->isVisible() && !tabs->isTabVisible(1));
        QVERIFY(!grants->isVisible() && presets->isVisible());
        presets->setCurrentIndex(1);
        QCOMPARE(page->property("ai_changes").toMap().value("ai/cloud_grants").toStringList().size(), 2);
        presets->setCurrentIndex(0);
        QTest::keyClick(advanced, Qt::Key_Space);
        QVERIFY(grants->isVisible());
        QVERIFY(grants->isColumnHidden(1) && !grants->isColumnHidden(2));
        for (int i = 0; i < grants->topLevelItemCount(); ++i) {
            auto *item = grants->topLevelItem(i);
            QCOMPARE(item->isHidden(), !item->data(2, Qt::CheckStateRole).isValid());
        }
        auto *filter = page->findChild<QLineEdit *>("ai_permission_filter");
        QVERIFY(filter && filter->isVisible());
        QTRY_VERIFY(filter->geometry().top() > advanced->geometry().bottom());
        QTRY_VERIFY(external->geometry().top() > presets->geometry().bottom());
        for (auto *area : dialog->findChildren<QScrollArea *>())
            if (area->isAncestorOf(grants))
                area->ensureWidgetVisible(grants);
        const auto *first = grants->topLevelItem(0);
        const auto bounds =
            grants->fontMetrics().boundingRect(0, 0, grants->columnWidth(0) - 16, 0, Qt::TextWordWrap, first->text(0));
        QTRY_VERIFY(grants->visualItemRect(first).height() >= bounds.height());
        capture_widget(dialog, "ai-permissions.png");
        QTest::keyClick(external, Qt::Key_Space);
        QVERIFY(!grants->isColumnHidden(1) && tabs->isTabVisible(1));
        tabs->setCurrentIndex(1);
        auto *endpoint = page->findChild<QLineEdit *>("ai_endpoint");
        QVERIFY(endpoint && !endpoint->isVisible());
        QCoreApplication::processEvents();
        for (auto *area : dialog->findChildren<QScrollArea *>())
            if (area->isAncestorOf(tabs))
                QCOMPARE(area->verticalScrollBar()->value(), 0);
        capture_widget(dialog, "ai-connection.png");
        tabs->setCurrentIndex(0);
        grants->setCurrentItem(grants->topLevelItem(0), 1);
        QTest::keyClick(grants, Qt::Key_Right);
        QCOMPARE(grants->currentColumn(), 2);
        QTest::keyClick(grants, Qt::Key_Space);
        QCOMPARE(grants->topLevelItem(0)->checkState(2), Qt::Checked);
        QCOMPARE(grants->topLevelItem(0)->checkState(1), Qt::Unchecked);
        QCOMPARE(presets->currentIndex(), 4);
        QCOMPARE(presets->currentText(), QCoreApplication::translate("AiService", "Custom access"));
        QTest::keyClick(external, Qt::Key_Space);
        QVERIFY(grants->isColumnHidden(1) && !tabs->isTabVisible(1));
        QTest::keyClick(advanced, Qt::Key_Space);
        QVERIFY(!grants->isVisible());
        for (const int index : {0, 2, 3, 4, 5}) {
            tabs->setCurrentIndex(index);
            if (index == 2) {
                QVERIFY(secret->isVisible());
                QCOMPARE(secret->echoMode(), QLineEdit::Password);
                models->setCurrentIndex(1);
                QVERIFY(!model->isVisible());
                QCOMPARE(model->text(), models->currentData().toString());
                models->setCurrentIndex(models->count() - 1);
                QVERIFY(model->isVisible());
                model->setText("test-model");
                models->setCurrentIndex(1);
            }
            if (index == 5)
                QVERIFY(!page->findChild<QPlainTextEdit *>("ai_payload")->isVisible());
            QCoreApplication::processEvents();
            capture_widget(dialog, QString("ai-settings-%1.png").arg(index));
        }
        buttons->button(QDialogButtonBox::Save)->click();
        QTRY_VERIFY(!desktop.window->findChild<QDialog *>("settings"));
        QVERIFY(service.settings.value("ai/enabled").toBool());
        QCOMPARE(service.settings.value("ai/cloud_grants").toStringList(), QStringList{"apps.read"});
        QVERIFY(service.settings.value("ai/mcp_grants").toStringList().isEmpty());
        desktop.trigger("ai_settings");
        dialog = desktop.window->findChild<QDialog *>("settings");
        QVERIFY(dialog);
        auto *enable = dialog->findChild<QCheckBox *>("ai_enabled");
        QVERIFY(enable && enable->isChecked());
        enable->click();
        dialog->reject();
        QTRY_VERIFY(!desktop.window->findChild<QDialog *>("settings"));
        QVERIFY(!service.settings.value("ai/enabled").toBool());
        desktop.window->show_overlay();
        QToolButton *monitor = nullptr;
        for (auto *widget : QApplication::topLevelWidgets())
            if (widget->objectName() == "search_overlay" && widget->isVisible())
                monitor = widget->findChild<QToolButton *>("overlay_monitor");
        QVERIFY(monitor);
        QTest::keyClick(monitor, Qt::Key_Space);
        QTRY_COMPARE(service.section(), "system_monitor");
        auto *page_content = desktop.window->findChild<QWidget *>("system_monitor");
        QVERIFY(page_content && !page_content->isWindow() && page_content->isVisible());
    }

    void settings_build_each_page_on_demand_and_preserve_unvisited_values() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        service.settings.setValue("shortcuts/search", "Ctrl+Shift+K");
        service.settings.setValue("files/result_limit", 123);
        desktop.trigger("settings");
        auto *dialog = desktop.window->findChild<QDialog *>("settings");
        QVERIFY(dialog);
        QVERIFY(dialog->findChild<QWidget *>("settings_general"));
        QVERIFY(!dialog->findChild<QWidget *>("settings_hotkeys"));
        QVERIFY(!dialog->findChild<QWidget *>("settings_files"));
        auto *appearance = dialog->findChild<QAbstractButton *>("settings_appearance_category");
        auto *general = dialog->findChild<QAbstractButton *>("settings_general_category");
        QVERIFY(appearance && general);
        appearance->click();
        auto *slider = dialog->findChild<QSlider *>("overlay_rows");
        QVERIFY(slider);
        slider->setValue(8);
        general->click();
        appearance->click();
        QCOMPARE(dialog->findChild<QSlider *>("overlay_rows"), slider);
        QCOMPARE(slider->value(), 8);
        dialog->findChild<QDialogButtonBox *>("settings_buttons")->button(QDialogButtonBox::Save)->click();
        QTRY_VERIFY(!desktop.window->findChild<QDialog *>("settings"));
        QCOMPARE(service.settings.value("search/overlay_rows").toInt(), 8);
        QCOMPARE(service.settings.value("shortcuts/search").toString(), "Ctrl+Shift+K");
        QCOMPARE(service.settings.value("files/result_limit").toInt(), 123);

        desktop.trigger("update_settings");
        dialog = desktop.window->findChild<QDialog *>("settings");
        QVERIFY(dialog);
        auto *update = dialog->findChild<QWidget *>("settings_update");
        QVERIFY(update && update->isVisible());
        dialog->reject();
    }

    void connect_only_one_folder() {
        QTranslator translator;
        if (qEnvironmentVariableIsSet("FORADECK_TEST_TRANSLATION")) {
            QVERIFY(translator.load(qEnvironmentVariable("FORADECK_TEST_TRANSLATION")));
            qApp->installTranslator(&translator);
        }
        QTemporaryDir directory(QDir::current().filePath("setup-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        QVERIFY(QDir().mkpath(root));
        for (const auto &path : {root + "/fixture-chosen.txt", directory.filePath("fixture-outside.txt")}) {
            QFile file(path);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QVERIFY(file.write("private text") > 0);
        }
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        auto *input = desktop.window->findChild<QLineEdit *>("search_input");
        auto *results = desktop.window->findChild<SearchResults *>("file_list");
        auto *find = desktop.window->findChild<QPushButton *>("library_find_file");
        QVERIFY(input && results && find && find->isVisible());
        capture_widget(desktop.window.get(), "empty-library.png");
        input->setText("fixture");
        find->click();
        const auto setup = [&] { return desktop.window->findChild<QDialog *>("file_search_setup"); };
        QTRY_VERIFY(setup() && setup()->isVisible());
        auto *dialog = setup();
        QVERIFY(dialog->property("foradeckPluginProtected").toBool());
        auto *folder = dialog->findChild<QLineEdit *>("setup_folder");
        auto *apply = dialog->findChild<QPushButton *>("setup_connect");
        auto *ocr = dialog->findChild<QCheckBox *>("setup_ocr");
        auto *documents = dialog->findChild<QCheckBox *>("setup_documents");
        QVERIFY(folder && apply && ocr && documents);
        QVERIFY(!ocr->isChecked() && !documents->isChecked());
        folder->setText(directory.filePath("missing"));
        apply->click();
        QVERIFY(dialog->isVisible());
        QVERIFY(!service.files->is_enabled());
        dialog->reject();
        QTRY_VERIFY(!setup());
        QVERIFY(!service.settings.contains("files/mode"));
        QCOMPARE(input->text(), "fixture");
        find->click();
        QTRY_VERIFY(setup());
        setup()->findChild<QLineEdit *>("setup_folder")->setText(root);
        capture_widget(setup(), "setup-folder.png");
        setup()->findChild<QPushButton *>("setup_connect")->click();
        QTRY_VERIFY(!setup());
        QVERIFY(service.file_search_active());
        QCOMPARE(service.settings.value("files/mode").toString(), "selected");
        QCOMPARE(service.settings.value("files/roots").toStringList(),
                 QStringList{QFileInfo(root).canonicalFilePath()});
        QVERIFY(service.files->analysis_scope().roots.isEmpty());
        QVERIFY(!service.files->content_available());
        QTRY_COMPARE(results->result_count(), 1);
        QCOMPARE(service.files->sources().size(), 1);
        QCOMPARE(input->text(), "fixture");
        QCOMPARE(service.selected_file(), FileManager::saved_path_identity(root + "/fixture-chosen.txt"));
        service.set_file_target(file_search_target::ocr);
        QTRY_COMPARE(results->result_count(), 0);
        QTRY_COMPARE(results->model()->index(0, 0).data().toString(),
                     QCoreApplication::translate("Fora.Deck", "Text recognition in images is off."));
        QCOMPARE(input->text(), "fixture");
        service.setup_file_search(desktop.window.get());
        QVERIFY(setup());
        QVERIFY(!setup()->findChild<QPushButton *>("setup_connect")->isEnabled());
        setup()->reject();
        desktop.reopen();
        QTRY_VERIFY(desktop.service->files->is_enabled());
        QVERIFY(!desktop.service->files->content_available());
        QVERIFY(!desktop.service->files->models()->downloading());
        desktop.service->setup_file_search(desktop.window.get());
        QVERIFY(setup());
        auto *change = setup()->findChild<QPushButton *>("setup_connect");
        auto *replace = setup()->findChild<QCheckBox *>("setup_replace");
        auto *read = setup()->findChild<QCheckBox *>("setup_documents");
        auto *location = setup()->findChild<QLineEdit *>("setup_folder");
        QVERIFY(change && replace && read && location);
        QVERIFY(!change->isEnabled() && !replace->isVisible());
        read->click();
        QVERIFY(change->isEnabled());
        change->click();
        QTRY_VERIFY(!setup());
        QTRY_VERIFY(desktop.service->files->content_available());
        const auto area = desktop.service->files->analysis_scope();
        QCOMPARE(area.roots, QStringList{FileManager::saved_path_identity(root)});
        QVERIFY(area.features.documents && !area.features.ocr && !area.features.photos && !area.features.video);
        desktop.service->setup_file_search(desktop.window.get());
        QVERIFY(setup());
        change = setup()->findChild<QPushButton *>("setup_connect");
        replace = setup()->findChild<QCheckBox *>("setup_replace");
        read = setup()->findChild<QCheckBox *>("setup_documents");
        location = setup()->findChild<QLineEdit *>("setup_folder");
        QVERIFY(change && replace && read && location);
        QVERIFY(read->isChecked() && !change->isEnabled());
        location->setText(directory.path());
        QVERIFY(replace->isVisible() && !replace->isChecked() && !change->isEnabled());
        QVERIFY(!read->isChecked());
        replace->click();
        QVERIFY(change->isEnabled());
        location->setText(root);
        QVERIFY(read->isChecked() && !replace->isVisible() && !change->isEnabled());
        setup()->reject();
    }

    void screenshot_to_attachment() {
        QTranslator translator;
        if (qEnvironmentVariableIsSet("FORADECK_TEST_TRANSLATION")) {
            QVERIFY(translator.load(qEnvironmentVariable("FORADECK_TEST_TRANSLATION")));
            qApp->installTranslator(&translator);
        }
        if (!qEnvironmentVariableIsSet("FORADECK_TEST_OCR"))
            QSKIP("Set FORADECK_TEST_OCR to exercise a local OCR engine.");
        QVERIFY(content_ocr::languages().contains("en"));
        QTemporaryDir directory(QDir::current().filePath("live-ocr-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("screenshots");
        QVERIFY(QDir().mkpath(root));
        const int family = QFontDatabase::addApplicationFont(QFINDTESTDATA("../assets/fonts/inter-regular.ttf"));
        QVERIFY(family >= 0);
        const auto screenshot = [&](const QString &component, int id) {
            QImage image(1050, 170, QImage::Format_RGB32);
            image.fill(Qt::white);
            QPainter painter(&image);
            painter.setFont(QFont(QFontDatabase::applicationFontFamilies(family).first(), 34));
            painter.drawText(image.rect(), Qt::AlignCenter, "Error LNK2019 in " + component);
            painter.end();
            const auto path =
                QDir(root).filePath(QStringLiteral("Длинное имя снимка экрана с сообщением об ошибке %1.png").arg(id));
            return image.save(path) ? path : QString{};
        };
        QVERIFY(!screenshot("Client", 1).isEmpty());
        QVERIFY(!screenshot("Editor", 2).isEmpty());
        const auto server = screenshot("Server", 3);
        QVERIFY(!server.isEmpty());
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        auto *input = desktop.window->findChild<QLineEdit *>("search_input");
        auto *library = desktop.window->findChild<SearchResults *>("file_list");
        QVERIFY(input && library);
        input->setText("LNK2019");
        service.setup_file_search(desktop.window.get());
        auto *dialog = desktop.window->findChild<QDialog *>("file_search_setup");
        QVERIFY(dialog);
        dialog->findChild<QLineEdit *>("setup_folder")->setText(root);
        dialog->findChild<QCheckBox *>("setup_ocr")->click();
        dialog->findChild<QPushButton *>("setup_connect")->click();
        QTRY_VERIFY(service.files->content_available());
        const auto area = service.files->analysis_scope();
        QCOMPARE(area.roots, QStringList{FileManager::saved_path_identity(root)});
        QVERIFY(area.features.ocr && !area.features.documents && !area.features.photos && !area.features.video);
        QVERIFY(!service.files->models()->installed() && !service.files->models()->downloading());
        QTRY_COMPARE_WITH_TIMEOUT(library->result_count(), 3, 30000);
        QCOMPARE(input->text(), "LNK2019");
        if (!content_ocr::languages().contains("ru")) {
            for (const auto target :
                 {file_search_target::ocr, file_search_target::everywhere, file_search_target::content})
                QTRY_COMPARE(service.empty_search_hint(target, "ошибка"), DesktopService::recognition_status("ошибка"));
        }
        desktop.window->resize(780, 740);
        auto *apps = desktop.window->findChild<QPushButton *>("search_applications");
        QVERIFY(apps);
        QTRY_VERIFY(apps->width() >= apps->sizeHint().width());
        QCoreApplication::processEvents();
        capture_widget(desktop.window.get(), "live-ocr-library.png");
        desktop.window->resize(appearance::scaled(service.settings, 1450), appearance::scaled(service.settings, 880));
        QTRY_VERIFY(desktop.window->findChild<QWidget *>("details")->isVisible());
        capture_widget(desktop.window.get(), "live-ocr-wide.png");
        input->setText("LNK2019 Server");
        QTRY_COMPARE(service.selected_file(), FileManager::saved_path_identity(server));
        desktop.window->show_overlay();
        QWidget *overlay = nullptr;
        for (auto *widget : QApplication::topLevelWidgets())
            if (widget->objectName() == "search_overlay" && widget->isVisible())
                overlay = widget;
        QVERIFY(overlay);
        auto *quick = overlay->findChild<SearchResults *>();
        auto *quick_input = overlay->findChild<QLineEdit *>("overlay_search_input");
        QVERIFY(quick && quick_input);
        quick_input->setText("LNK2019");
        QTRY_COMPARE(quick->result_count(), 3);
        capture_widget(overlay, "live-ocr-overlay.png");
        const auto fourth = screenshot("Mobile", 4);
        QVERIFY(!fourth.isEmpty());
        QTRY_COMPARE_WITH_TIMEOUT(quick->result_count(), 4, 30000);
        quick_input->setText("LNK2019 Editor");
        quick_input->setText("LNK2019 Mobile");
        QTRY_COMPARE(quick->result_count(), 1);
        QTRY_VERIFY(quick->model()->index(0, 0).data().toString().contains("4.png"));
        quick_input->selectAll();
        QTest::keyClick(quick_input, Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(QApplication::clipboard()->text(), quick_input->text());
        quick_input->deselect();
        QTest::keyClick(quick_input, Qt::Key_C, Qt::ControlModifier);
        QTRY_VERIFY(QApplication::clipboard()->mimeData()->hasUrls());
        QCOMPARE(normalized_path(QApplication::clipboard()->mimeData()->urls().first().toLocalFile()),
                 normalized_path(fourth));
        QVERIFY(QFileInfo::exists(fourth));
    }

    void settings_cannot_restore_replaced_search_scope() {
        QTemporaryDir directory(QDir::current().filePath("settings-scope-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto first = directory.filePath("first");
        const auto second = directory.filePath("second");
        QVERIFY(QDir().mkpath(first) && QDir().mkpath(second));
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        const auto setup = [&] { return desktop.window->findChild<QDialog *>("file_search_setup"); };
        service.setup_file_search(desktop.window.get());
        QVERIFY(setup());
        setup()->findChild<QLineEdit *>("setup_folder")->setText(first);
        setup()->findChild<QCheckBox *>("setup_documents")->click();
        setup()->findChild<QPushButton *>("setup_connect")->click();
        QTRY_VERIFY(!setup());
        QTRY_VERIFY(service.files->content_available());

        desktop.trigger("settings");
        QPointer<QDialog> settings = desktop.window->findChild<QDialog *>("settings");
        QVERIFY(settings);
        settings->findChild<QPushButton *>("settings_appearance_category")->click();
        auto *rows = settings->findChild<QSlider *>("overlay_rows");
        QVERIFY(rows);
        rows->setValue(8);
        settings->findChild<QPushButton *>("settings_smart_search_category")->click();
        QVERIFY(settings->findChild<QCheckBox *>("smart_search_enabled")->isChecked());
        settings->findChild<QPushButton *>("settings_help_category")->click();
        auto *help = settings->findChild<QWidget *>("settings_help");
        auto *tutorial = desktop.window->findChild<QAction *>("tutorial");
        QVERIFY(help && tutorial);
        for (auto *button : help->findChildren<QPushButton *>())
            if (button->text() == tutorial->text())
                button->click();
        auto *tour = settings->findChild<QDialog *>("tutorial");
        QVERIFY(tour);
        tour->findChild<QPushButton *>("tutorial_find_file")->click();
        QTRY_VERIFY(setup());
        setup()->findChild<QLineEdit *>("setup_folder")->setText(second);
        setup()->findChild<QCheckBox *>("setup_replace")->click();
        setup()->findChild<QPushButton *>("setup_connect")->click();
        QTRY_VERIFY(!setup());
        QVERIFY(!service.files->content_available());
        QVERIFY(settings && settings->isVisible());
        settings->findChild<QDialogButtonBox *>("settings_buttons")->button(QDialogButtonBox::Save)->click();
        QVERIFY(!service.settings.value("content/enabled").toBool());
        QVERIFY(service.settings.value("content/roots").toStringList().isEmpty());
        QVERIFY(service.files->analysis_scope().roots.isEmpty());
        QCOMPARE(service.settings.value("files/roots").toStringList(),
                 QStringList{QFileInfo(second).canonicalFilePath()});
        QVERIFY(settings && settings->isVisible());
        settings->findChild<QPushButton *>("settings_smart_search_category")->click();
        QVERIFY(!settings->findChild<QCheckBox *>("smart_search_enabled")->isChecked());
        settings->findChild<QDialogButtonBox *>("settings_buttons")->button(QDialogButtonBox::Save)->click();
        QTRY_VERIFY(!settings);
        QCOMPARE(service.settings.value("search/overlay_rows").toInt(), 8);
        QTRY_VERIFY(!service.files->indexing_names());
        QCOMPARE(service.files->sources().size(), 1);
        QCOMPARE(service.files->sources().first().root, FileManager::saved_path_identity(second));
    }

    void setup_cannot_overwrite_permissions_from_another_window() {
        QTemporaryDir directory(QDir::current().filePath("parallel-setup-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto chosen = directory.filePath("chosen");
        QVERIFY(QDir().mkpath(chosen));
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        service.setup_file_search(desktop.window.get());
        QPointer<QDialog> old = desktop.window->findChild<QDialog *>("file_search_setup");
        QVERIFY(old);
        old->findChild<QLineEdit *>("setup_folder")->setText(directory.path());
        old->findChild<QCheckBox *>("setup_documents")->click();

        QWidget other_window;
        other_window.show();
        service.setup_file_search(&other_window);
        QPointer<QDialog> current = other_window.findChild<QDialog *>("file_search_setup");
        QVERIFY(current);
        current->findChild<QLineEdit *>("setup_folder")->setText(chosen);
        current->findChild<QPushButton *>("setup_connect")->click();
        QTRY_VERIFY(!current);
        QVERIFY(old && old->isVisible());
        old->findChild<QPushButton *>("setup_connect")->click();
        QCOMPARE(service.settings.value("files/roots").toStringList(),
                 QStringList{QFileInfo(chosen).canonicalFilePath()});
        QVERIFY(!service.settings.value("content/enabled").toBool());
        QVERIFY(!service.files->content_available());
        QVERIFY(old && old->isVisible());
        old->reject();
    }

    void setup_requires_an_available_folder_when_granting_content_access() {
        QTemporaryDir directory(QDir::current().filePath("offline-setup-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto chosen = directory.filePath("disconnected");
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        service.setup_file_search(desktop.window.get());
        QPointer<QDialog> dialog = desktop.window->findChild<QDialog *>("file_search_setup");
        QVERIFY(dialog);
        dialog->findChild<QLineEdit *>("setup_folder")->setText(chosen);
        auto *documents = dialog->findChild<QCheckBox *>("setup_documents");
        auto *apply = dialog->findChild<QPushButton *>("setup_connect");
        QVERIFY(documents && apply);
        documents->click();
        QVERIFY(QDir().mkpath(chosen));
        apply->click();
        QVERIFY(dialog && dialog->isVisible());
        QVERIFY(!service.files->is_enabled());
        QVERIFY(!service.settings.contains("content/roots"));
        QVERIFY(!documents->isChecked());
        documents->click();
        apply->click();
        QTRY_VERIFY(!dialog);
        QCOMPARE(service.approved_content_folders(), QStringList{QFileInfo(chosen).canonicalFilePath()});
    }

    void smart_search_follows_file_search_by_default() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        const auto open = [&] {
            desktop.trigger("settings");
            auto *dialog = desktop.window->findChild<QDialog *>("settings");
            if (dialog)
                if (auto *category = dialog->findChild<QAbstractButton *>("settings_smart_search_category")) {
                    category->click();
                    return dialog;
                }
            return static_cast<QDialog *>(nullptr);
        };
        auto *dialog = open();
        QVERIFY(dialog);
        auto *enabled = dialog->findChild<QCheckBox *>("smart_search_enabled");
        auto *folders = dialog->findChild<QListWidget *>("smart_search_roots");
        QVERIFY(enabled && enabled->isChecked() && folders && folders->count() == 0);
        auto *limited = dialog->findChild<QCheckBox *>("smart_search_limited");
        QVERIFY(limited && !limited->isChecked());
        QVERIFY(!service.files->models()->downloading());
        QVERIFY(!service.files->models()->installed());
        folders->addItem(QDir::tempPath());
        enabled->setChecked(false);
        dialog->reject();
        QTRY_VERIFY(!desktop.window->findChild<QDialog *>("settings"));
        QVERIFY(!service.settings.contains("content/roots"));
        QVERIFY(!service.settings.contains("content/enabled"));
        dialog = open();
        QVERIFY(dialog);
        enabled = dialog->findChild<QCheckBox *>("smart_search_enabled");
        QVERIFY(enabled && enabled->isChecked());
        enabled->setChecked(false);
        dialog->findChild<QDialogButtonBox *>("settings_buttons")->button(QDialogButtonBox::Save)->click();
        QTRY_VERIFY(!desktop.window->findChild<QDialog *>("settings"));
        QCOMPARE(service.settings.value("content/enabled", true).toBool(), false);
        desktop.reopen();
        QTRY_VERIFY(desktop.service->is_ready());
        dialog = open();
        QVERIFY(dialog);
        QVERIFY(!dialog->findChild<QCheckBox *>("smart_search_enabled")->isChecked());
        QVERIFY(!desktop.service->files->models()->downloading());
    }

    void selected_mode_requires_explicit_content_consent_data() {
        QTest::addColumn<bool>("visit_smart_first");
        QTest::newRow("settings-first") << true;
        QTest::newRow("choose-first") << false;
    }

    void selected_mode_requires_explicit_content_consent() {
        QFETCH(bool, visit_smart_first);
        QTemporaryDir directory(QDir::current().filePath("consent-XXXXXX"));
        QVERIFY(directory.isValid());
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        const auto open = [&] {
            desktop.trigger("settings");
            return desktop.window->findChild<QDialog *>("settings");
        };
        auto *dialog = open();
        QVERIFY(dialog);
        auto *smart = dialog->findChild<QPushButton *>("settings_smart_search_category");
        auto *files = dialog->findChild<QPushButton *>("settings_files_category");
        QVERIFY(smart && files);
        if (visit_smart_first)
            smart->click();
        files->click();
        auto *mode = dialog->findChild<QComboBox *>("file_search_mode");
        auto *folders = dialog->findChild<QListWidget *>("file_search_roots");
        QVERIFY(mode && folders);
        mode->setCurrentIndex(mode->findData("selected"));
        folders->addItem(directory.path());
        smart->click();
        auto *enabled = dialog->findChild<QCheckBox *>("smart_search_enabled");
        QVERIFY(enabled && !enabled->isChecked());
        dialog->findChild<QDialogButtonBox *>("settings_buttons")->button(QDialogButtonBox::Save)->click();
        QTRY_VERIFY(!desktop.window->findChild<QDialog *>("settings"));
        QVERIFY(desktop.service->files->is_enabled());
        QVERIFY(!desktop.service->files->content_available());
        desktop.reopen();
        QTRY_VERIFY(desktop.service->is_ready() && !desktop.service->files->indexing_names());
        QVERIFY(desktop.service->files->analysis_scope().roots.isEmpty());
        dialog = open();
        QVERIFY(dialog);
        dialog->findChild<QPushButton *>("settings_smart_search_category")->click();
        enabled = dialog->findChild<QCheckBox *>("smart_search_enabled");
        QVERIFY(enabled && !enabled->isChecked());
        enabled->click();
        dialog->findChild<QDialogButtonBox *>("settings_buttons")->button(QDialogButtonBox::Save)->click();
        QTRY_VERIFY(!desktop.window->findChild<QDialog *>("settings"));
        QTRY_COMPARE(desktop.service->files->analysis_scope().roots,
                     QStringList{FileManager::saved_path_identity(directory.path())});
    }

    void smart_search_approval_does_not_restore_old_filename_roots() {
        QTemporaryDir directory(QDir::current().filePath("content-scope-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto root = directory.filePath("chosen");
        QVERIFY(QDir().mkpath(root));
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        desktop.service->settings.setValue("files/roots", QStringList{directory.path()});
        desktop.trigger("settings");
        auto *dialog = desktop.window->findChild<QDialog *>("settings");
        QVERIFY(dialog);
        dialog->findChild<QPushButton *>("settings_smart_search_category")->click();
        auto *limited = dialog->findChild<QCheckBox *>("smart_search_limited");
        auto *folders = dialog->findChild<QListWidget *>("smart_search_roots");
        QVERIFY(limited && folders);
        limited->setChecked(true);
        folders->addItem(root);
        auto *apply = dialog->findChild<QDialogButtonBox *>("settings_buttons")->button(QDialogButtonBox::Save);
        apply->click();
        QVERIFY(dialog->isVisible());
        QVERIFY(!desktop.service->files->is_enabled());
        QCOMPARE(desktop.service->settings.value("files/roots").toStringList(), QStringList{directory.path()});
        auto *old = dialog->findChild<QListWidget *>("file_search_roots");
        QVERIFY(old && old->isVisible());
        old->clear();
        apply->click();
        QTRY_VERIFY(!desktop.window->findChild<QDialog *>("settings"));
        QTRY_VERIFY(desktop.service->files->is_enabled() && !desktop.service->files->indexing_names());
        QCOMPARE(desktop.service->settings.value("files/mode").toString(), "selected");
        QCOMPARE(desktop.service->files->sources().size(), 1);
        QCOMPARE(desktop.service->files->analysis_scope().roots, QStringList{FileManager::saved_path_identity(root)});
    }

    void default_content_access_stays_with_its_profile_data() {
        QTest::addColumn<QString>("mode");
        QTest::newRow("basic") << QString("basic");
        QTest::newRow("full") << QString("full");
    }

    void default_content_access_stays_with_its_profile() {
        QFETCH(QString, mode);
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        desktop.trigger("settings");
        QPointer<QDialog> dialog = desktop.window->findChild<QDialog *>("settings");
        QVERIFY(dialog);
        dialog->findChild<QPushButton *>("settings_files_category")->click();
        auto *choice = dialog->findChild<QComboBox *>("file_search_mode");
        auto *exclusions = dialog->findChild<QListWidget *>("file_search_exclusions");
        QVERIFY(choice && exclusions);
        QVERIFY(!dialog->findChild<QWidget *>("settings_smart_search"));
        // Verify the automatic permission without enumerating the test host's files.
        exclusions->addItems(FileManager::volume_roots());
        choice->setCurrentIndex(choice->findData(mode));
        dialog->findChild<QDialogButtonBox *>("settings_buttons")->button(QDialogButtonBox::Save)->click();
        QTRY_VERIFY(!dialog);
        const auto binding = service.settings.value("content/binding").toString();
        QVERIFY(!binding.isEmpty());
        QVERIFY(!service.limit_content_folders());
        QTRY_VERIFY(service.files->content_available());

        QTemporaryDir moved;
        QVERIFY(moved.isValid());
        service.settings.sync();
        QVERIFY(QFile::copy(service.settings.fileName(), moved.filePath("settings.ini")));
        DesktopService copy(nullptr, moved.path(), moved.filePath("library.sqlite"));
        MainWindow window(copy);
        window.show();
        QTRY_VERIFY(copy.is_ready() && copy.files->is_enabled());
        QVERIFY(copy.limit_content_folders());
        QVERIFY(!copy.files->content_available());
        window.findChild<QAction *>("settings")->trigger();
        dialog = window.findChild<QDialog *>("settings");
        QVERIFY(dialog);
        dialog->findChild<QPushButton *>("settings_files_category")->click();
        dialog->findChild<QDialogButtonBox *>("settings_buttons")->button(QDialogButtonBox::Save)->click();
        QTRY_VERIFY(!dialog);
        QCOMPARE(copy.settings.value("content/binding").toString(), binding);
        QVERIFY(!copy.files->content_available());
    }

    void smart_search_requires_local_folder_approval() {
        QTemporaryDir photos;
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        auto &settings = desktop.service->settings;
        settings.setValue("files/mode", "basic");
        settings.setValue("files/exclusions", FileManager::volume_roots());
        settings.setValue("content/enabled", true);
        settings.setValue("content/binding", "different profile");
        settings.setValue("content/roots", QStringList{photos.path()});
        settings.sync();
        desktop.reopen();
        QTRY_VERIFY(desktop.service->files->is_enabled());
        QVERIFY(desktop.service->files->analysis_scope().roots.isEmpty());
        desktop.trigger("settings");
        auto *dialog = desktop.window->findChild<QDialog *>("settings");
        QVERIFY(dialog);
        auto *category = dialog->findChild<QPushButton *>("settings_smart_search_category");
        QVERIFY(category);
        category->click();
        auto *folders = dialog->findChild<QListWidget *>("smart_search_roots");
        QVERIFY(folders && folders->count() == 0);
    }

    void smart_search_uses_both_windows() {
        const auto root = qEnvironmentVariable("FORADECK_SIGLIP_FIXTURES");
        if (root.isEmpty())
            QSKIP("Local model and reference photographs required.");
        QTranslator translator;
        if (qEnvironmentVariableIsSet("FORADECK_TEST_TRANSLATION")) {
            QVERIFY(translator.load(qEnvironmentVariable("FORADECK_TEST_TRANSLATION")));
            qApp->installTranslator(&translator);
        }
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        QVERIFY(install_test_model(root, service.files->models()->directory()));
        const auto photos = root + "/photos";
        QTemporaryDir other(root + "/contents-XXXXXX");
        QVERIFY(other.isValid());
        const auto example = qEnvironmentVariable("FORADECK_TEST_PLANE");
        const auto plane = other.filePath("777-2.bmp");
        const auto copy = other.filePath("0458.png");
        QVERIFY(QImage(photos + "/0332.jpg").scaledToWidth(240, Qt::SmoothTransformation).save(copy));
        if (!example.isEmpty())
            QVERIFY(QFile::copy(example, plane));
        QFile note(other.filePath("1928.txt"));
        QVERIFY(note.open(QIODevice::WriteOnly));
        QVERIFY(note.write(QStringLiteral("Обсуждение проекта перенесли на пятницу").toUtf8()) > 0);
        note.close();
        const auto clip = other.filePath("0481.mp4");
        const bool video = QFileInfo::exists(root + "/video/0481.mp4");
        if (video)
            QVERIFY(QFile::copy(root + "/video/0481.mp4", clip));
        auto excluded = FileManager::volume_roots();
        const auto allowed = FileManager::saved_path_identity(root);
        excluded.removeIf(
            [&](const auto &volume) { return allowed.startsWith(volume.endsWith('/') ? volume : volume + '/'); });
        // Keep the Basic drive-level scan away from unrelated folders on the fixture volume.
        for (const auto &volume : FileManager::volume_roots()) {
            if (!allowed.startsWith(volume.endsWith('/') ? volume : volume + '/'))
                continue;
            for (const auto &child : QDir(volume).entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot)) {
                const auto key = FileManager::saved_path_identity(child.absoluteFilePath());
                if (allowed != key && !allowed.startsWith(key + '/'))
                    excluded.append(key);
                else if (child.isDir() && allowed != key)
                    for (const auto &file : QDir(key).entryInfoList(QDir::Files))
                        excluded.append(file.absoluteFilePath());
            }
        }
        for (const auto location :
             {QStandardPaths::DesktopLocation, QStandardPaths::DocumentsLocation, QStandardPaths::DownloadLocation})
            excluded.append(QStandardPaths::writableLocation(location));
        service.settings.setValue("files/exclusions", excluded);
        service.settings.setValue("files/mode", "basic");
        service.settings.setValue("files/roots", QStringList{photos, other.path()});
        desktop.trigger("settings");
        auto *dialog = desktop.window->findChild<QDialog *>("settings");
        QVERIFY(dialog);
        auto *category = dialog->findChild<QPushButton *>("settings_smart_search_category");
        QVERIFY(category);
        category->click();
        auto *folders = dialog->findChild<QListWidget *>("smart_search_roots");
        QVERIFY(folders);
        QCOMPARE(folders->count(), 0);
        capture_widget(dialog, "smart-search-settings.png");
        QVERIFY(service.files->analysis_scope().roots.isEmpty());
        dialog->findChild<QDialogButtonBox *>("settings_buttons")->button(QDialogButtonBox::Save)->click();
        QTRY_VERIFY(!desktop.window->findChild<QDialog *>("settings"));
        QTRY_VERIFY_WITH_TIMEOUT(service.files->content_available(), 10000);
        QTRY_VERIFY_WITH_TIMEOUT(service.files->analysis_progress().ready >= (video ? 7 : 6) + !example.isEmpty(),
                                 60000);
        QVERIFY(!service.settings.value("content/binding").toString().isEmpty());
        service.set_searching_files(true);
        auto *input = desktop.window->findChild<QLineEdit *>("search_input");
        auto *library = desktop.window->findChild<SearchResults *>("file_list");
        auto *mode = desktop.window->findChild<QComboBox *>("file_search_target");
        QVERIFY(input && library && mode && mode->isVisible());
        if (!example.isEmpty()) {
            for (const auto &query : QStringList{QStringLiteral("самолет фото"), QStringLiteral("самолёт"),
                                                 QStringLiteral("фото самолета"), QStringLiteral("airplane photo")}) {
                input->setText(query);
                QTRY_COMPARE_WITH_TIMEOUT(service.selected_file(), FileManager::saved_path_identity(plane), 30000);
                QVERIFY(library->model()->index(0, 0).data().toString().contains("777-2.bmp"));
            }
            input->setText(QStringLiteral("самолет фото"));
            QTRY_VERIFY(!service.file_match_detail().isEmpty());
            capture_widget(desktop.window.get(), "smart-search-airplane.png");
        }
        const auto photo = FileManager::saved_path_identity(photos + "/0332.jpg");
        input->setText(QStringLiteral("собака с воздушным шариком .jpg"));
        QTRY_COMPARE_WITH_TIMEOUT(service.selected_file(), photo, 30000);
        QVERIFY(library->model()->index(0, 0).data().toString().contains("0332.jpg"));
        capture_widget(desktop.window.get(), "smart-search-library.png");
        library->find_similar(photo);
        QTRY_COMPARE_WITH_TIMEOUT(service.selected_file(), FileManager::saved_path_identity(copy), 30000);
        QVERIFY(!library->model()->index(0, 0).data().toString().contains("0332.jpg"));
        auto *sample = input->findChild<QAction *>("search_by_image");
        QVERIFY(sample);
        sample->trigger();
        QTRY_COMPARE_WITH_TIMEOUT(service.selected_file(), photo, 30000);
        QCOMPARE(input->text(), QStringLiteral("собака с воздушным шариком .jpg"));
        input->setText(QStringLiteral("перенесли на пятницу .txt"));
        QTRY_COMPARE(service.selected_file(), FileManager::saved_path_identity(note.fileName()));
        QVERIFY(service.file_match_detail().contains(QStringLiteral("перенесли")));
        capture_widget(desktop.window.get(), "smart-search-document.png");
        if (video) {
            input->setText(QStringLiteral("собака с воздушным шариком .mp4"));
            QTRY_COMPARE(service.selected_file(), FileManager::saved_path_identity(clip));
            QVERIFY(service.file_match_detail().contains("00:00:05"));
            capture_widget(desktop.window.get(), "smart-search-video.png");
        }
        input->setText("no_such_image_493857.pdf");
        QVERIFY(service.selected_file() != photo);
        mode->setCurrentIndex(mode->findData("names"));
        input->setText("dog with a balloon .jpg");
        QTest::qWait(250);
        QVERIFY(service.selected_file() != photo);
        mode->setCurrentIndex(mode->findData("content"));
        QTRY_COMPARE(service.selected_file(), photo);
        desktop.window->show_overlay();
        QWidget *overlay = nullptr;
        for (auto *widget : QApplication::topLevelWidgets())
            if (widget->objectName() == "search_overlay" && widget->isVisible())
                overlay = widget;
        QVERIFY(overlay);
        auto *quick = overlay->findChild<SearchResults *>();
        auto *quick_input = overlay->findChild<QLineEdit *>("overlay_search_input");
        auto *quick_mode = overlay->findChild<QComboBox *>("file_search_target");
        QVERIFY(quick && quick_input && quick_mode);
        QCOMPARE(quick_mode->currentData().toString(), "content");
        if (!example.isEmpty()) {
            quick_input->setText(QStringLiteral("самолет фото"));
            QTRY_VERIFY_WITH_TIMEOUT(quick->model()->index(0, 0).data().toString().contains("777-2.bmp"), 15000);
            capture_widget(overlay, "smart-search-airplane-quick.png");
        }
        quick_input->setText("snowy mountains");
        QTest::qWait(110);
        quick_input->setText(QStringLiteral("собака с шариком .jpg"));
        QTRY_VERIFY(quick->model()->index(0, 0).data().toString().contains("0332.jpg"));
        capture_widget(overlay, "smart-search-quick.png");
        quick_input->setText(QStringLiteral("перенесли на пятницу"));
        QTRY_VERIFY(quick->model()->index(0, 0).data().toString().contains("1928.txt"));
        if (video) {
            quick_input->setText("dog with a balloon .mp4");
            QTRY_VERIFY(quick->model()->index(0, 0).data().toString().contains("00:00:05"));
            capture_widget(overlay, "smart-search-video-quick.png");
        }
        service.files->configure(file_search_mode::basic, {}, excluded, {false, {photos, other.path()}});
        QTRY_VERIFY(!quick->model()->index(0, 0).data().toString().contains("0332.jpg"));
        QTRY_VERIFY(service.selected_file() != photo);
        QTRY_VERIFY(service.file_match_detail().isEmpty());
        QVERIFY(!quick->model()->index(0, 0).data().toString().contains("00:00:05"));
    }

    void file_search_folders_only_remove_selected_entries() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        const QStringList roots{QDir::tempPath()};
        const QStringList exclusions{desktop.file("notes.txt", "notes")};
        QVERIFY(!exclusions.first().isEmpty());
        service.settings.setValue("files/roots", roots);
        service.settings.setValue("files/hidden_recent", roots);
        service.settings.setValue("files/exclusions", exclusions);
        desktop.trigger("settings");
        auto *dialog = desktop.window->findChild<QDialog *>("settings");
        QVERIFY(dialog);
        auto *section = dialog->findChild<QAbstractButton *>("settings_files_category");
        QVERIFY(section);
        section->click();
        auto *page = dialog->findChild<QWidget *>("settings_files");
        QVERIFY(page);
        QList<QPushButton *> buttons;
        for (auto *button : page->findChildren<QPushButton *>())
            if (button->text() == QCoreApplication::translate("Fora.Deck", "Remove selected"))
                buttons.append(button);
        const QStringList lists{"file_search_roots", "file_search_exclusions", "recent_exclusions"};
        QCOMPARE(buttons.size(), lists.size());
        for (int i = 0; i < buttons.size(); ++i) {
            auto *list = page->findChild<QListWidget *>(lists.at(i));
            QVERIFY(list);
            QCOMPARE(list->count(), 1);
            auto *remove = buttons.at(i);
            list->setCurrentRow(0);
            QVERIFY(remove->isEnabled());
            QTest::keyClick(list, Qt::Key_Space, Qt::ControlModifier);
            QVERIFY(list->selectedItems().isEmpty());
            remove->click();
            QCOMPARE(list->count(), 1);
            QVERIFY(!remove->isEnabled());
            list->item(0)->setSelected(true);
            QVERIFY(remove->isEnabled());
            remove->click();
            QCOMPARE(list->count(), 0);
            QVERIFY(!remove->isEnabled());
        }
        dialog->reject();
        QCOMPARE(service.settings.value("files/roots").toStringList(), roots);
        QCOMPARE(service.settings.value("files/hidden_recent").toStringList(), roots);
        QCOMPARE(service.settings.value("files/exclusions").toStringList(), exclusions);
    }

    void file_index_details_are_visible_with_keyboard_navigation() {
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        desktop.trigger("settings");
        auto *dialog = desktop.window->findChild<QDialog *>("settings");
        QVERIFY(dialog);
        dialog->resize(dialog->minimumSize());
        auto *section = dialog->findChild<QAbstractButton *>("settings_files_category");
        QVERIFY(section);
        section->click();
        auto *details = dialog->findChild<QPlainTextEdit *>("file_index_diagnostics");
        auto *surface = dialog->findChild<QFrame *>("settings_surface");
        QVERIFY(details && surface);
        auto *pages = surface->findChild<QStackedWidget *>();
        QVERIFY(pages);
        auto *page = qobject_cast<QScrollArea *>(pages->currentWidget());
        QVERIFY(page);
        QTRY_VERIFY(details->isVisible());
        section->setFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(section->hasFocus(), 2000);
        for (int i = 0; i < 20 && !details->hasFocus(); ++i) {
            QVERIFY(dialog->focusWidget());
            QTest::keyClick(dialog->focusWidget(), Qt::Key_Tab);
            QCoreApplication::processEvents();
        }
        QVERIFY(details->hasFocus());
        auto *viewport = page->viewport();
        const auto visible_height = [=] {
            const QRect rect(details->mapTo(viewport, QPoint{}), details->size());
            return viewport->rect().intersected(rect).height();
        };
        QTRY_COMPARE_WITH_TIMEOUT(visible_height(), qMin(details->height(), viewport->height()), 1000);
    }

    void settings_hints_and_links() {
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        desktop.trigger("settings");
        auto *dialog = desktop.window->findChild<QDialog *>("settings");
        QVERIFY(dialog);
        auto *hint = dialog->findChild<QLabel *>("language_restart_hint");
        auto *language = dialog->findChild<QComboBox *>();
        QVERIFY(hint && language && language->property("setting_key") == "interface/language");
        QVERIFY(!hint->isVisible());
        const auto initial = language->currentIndex();
        language->setCurrentIndex((initial + 1) % language->count());
        QVERIFY(hint->isVisible());
        language->setCurrentIndex(initial);
        QVERIFY(!hint->isVisible());

        auto *files = dialog->findChild<QPushButton *>("settings_files_category");
        QVERIFY(files);
        files->click();
        auto *mode = dialog->findChild<QComboBox *>("file_search_mode");
        auto *scope = dialog->findChild<QLabel *>("file_search_scope");
        QVERIFY(mode && scope);
        QSet<QString> descriptions;
        for (const auto *value : {"off", "basic", "full"}) {
            mode->setCurrentIndex(mode->findData(value));
            QVERIFY(!scope->text().isEmpty());
            descriptions.insert(scope->text());
        }
        QCOMPARE(descriptions.size(), 3);
        QVERIFY(!desktop.service->files->is_enabled());

#ifdef Q_OS_WIN
        // Windows opens URLs through Qt. Intercept the request without launching a browser.
        QSignalSpy opened(this, &DesktopMotionTest::link_opened);
        QDesktopServices::setUrlHandler("https", this, "link_opened");
        const auto restore_handler = qScopeGuard([] { QDesktopServices::unsetUrlHandler("https"); });
#endif
        for (const auto &name : {QStringLiteral("settings_help"), QStringLiteral("settings_about")}) {
            auto *category = dialog->findChild<QPushButton *>(name + "_category");
            QVERIFY(category);
            category->click();
            auto *page = dialog->findChild<QWidget *>(name);
            QVERIFY(page);
            const auto links = page->findChildren<QPushButton *>();
            for (const auto &url : {QUrl("https://forasource.github.io/"),
                                    QUrl("https://github.com/ForaSource/Fora.Deck/blob/main/docs/README.md")}) {
                const auto link = std::ranges::find(links, url.toString(), &QWidget::toolTip);
                QVERIFY(link != links.end() && (*link)->isVisible());
#ifdef Q_OS_WIN
                (*link)->click();
                QCOMPARE(opened.size(), 1);
                QCOMPARE(opened.takeFirst().first().toUrl(), url);
#endif
            }
        }
        dialog->reject();
    }

    void settings_pages_fit() {
        const auto old_version = QCoreApplication::applicationVersion();
        const auto restore_version = qScopeGuard([&] { QCoreApplication::setApplicationVersion(old_version); });
        QCoreApplication::setApplicationVersion(qEnvironmentVariable("FORADECK_TEST_VERSION", "1.2.3"));
        QTranslator translator;
        QTranslator widgets;
        if (qEnvironmentVariableIsSet("FORADECK_TEST_TRANSLATION")) {
            QVERIFY(translator.load(qEnvironmentVariable("FORADECK_TEST_TRANSLATION")));
            qApp->installTranslator(&translator);
            QVERIFY(widgets.load(QFileInfo(translator.filePath()).dir().filePath("qt_widgets_ru.qm")));
            qApp->installTranslator(&widgets);
        }
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        desktop.trigger("settings");
        auto *dialog = desktop.window->findChild<QDialog *>("settings");
        QVERIFY(dialog);
        auto *surface = dialog->findChild<QFrame *>("settings_surface");
        QVERIFY(surface);
        auto *pages = surface->findChild<QStackedWidget *>();
        auto *navigation = dialog->findChild<QScrollArea *>("settings_navigation");
        QVERIFY(pages && navigation);
        const auto categories = navigation->findChildren<QPushButton *>();
        QCOMPARE(categories.size(), pages->count());
        auto *buttons = dialog->findChild<QDialogButtonBox *>();
        QVERIFY(buttons);
        const auto initial_size = dialog->size();
        for (const auto size : {initial_size, dialog->minimumSize()}) {
            dialog->resize(size);
            for (auto *category : categories) {
                category->click();
                QCoreApplication::processEvents();
                auto *page = qobject_cast<QScrollArea *>(pages->currentWidget());
                QVERIFY(page);
                const auto name = category->objectName();
                QCOMPARE(name, page->widget()->objectName() + "_category");
                QVERIFY(!category->accessibleName().isEmpty());
                const auto center = category->mapTo(navigation->viewport(), category->rect().center());
                QVERIFY(navigation->viewport()->rect().contains(center));
                QVERIFY(dialog->rect().contains(buttons->geometry()));
                capture_widget(dialog, name + QString::number(size.width()) + ".png");
                if (!category->text().isEmpty())
                    QVERIFY(category->width() >= category->fontMetrics().horizontalAdvance(category->text()) +
                                                     category->iconSize().width() + 32);
                QVERIFY2(page->horizontalScrollBar()->maximum() == 0, qPrintable(name));
                if (auto *tabs = page->findChild<QTabBar *>("shortcut_tabs")) {
                    for (int i = 0; i < tabs->count(); ++i) {
                        tabs->setCurrentIndex(i);
                        QCoreApplication::processEvents();
                        QCOMPARE(page->horizontalScrollBar()->maximum(), 0);
                        capture_widget(dialog, "shortcuts-" + QString::number(i) + "-" + QString::number(size.width()) +
                                                   ".png");
                    }
                }
            }
            QCOMPARE(navigation->horizontalScrollBar()->maximum(), 0);
            if (initial_size == dialog->minimumSize())
                break;
        }
        dialog->resize(initial_size);
        desktop.trigger("update_settings");
        auto *bar = dialog->findChild<QProgressBar *>("update_progress");
        auto *percentage = dialog->findChild<QLabel *>("update_percentage");
        auto *cancel = dialog->findChild<QPushButton *>("cancel_update");
        auto *check = dialog->findChild<QPushButton *>("check_update");
        QVERIFY(bar && percentage && cancel && check);
        QVERIFY(check->isVisible());
        QVERIFY(!bar->isVisible());
        auto &updates = desktop.service->updates;
        // Intercept the request synchronously before the checker can contact GitHub.
        connect(&updates, &UpdateChecker::check_started, dialog, [&] {
            const auto stop = qScopeGuard([&] { updates.cancel(); });
            QVERIFY(bar->isVisible());
            QCOMPARE(bar->maximum(), 0);
            emit updates.download_progress(3565158, 110939340);
            QCoreApplication::processEvents();
            capture_widget(dialog, "download.png");
            QVERIFY(bar->isVisible() && percentage->isVisible() && cancel->isVisible() && !check->isVisible());
            QVERIFY(dialog->rect().contains(QRect(bar->mapTo(dialog, QPoint()), bar->size())));
            cancel->click();
            QVERIFY(!updates.is_busy());
            QCOMPARE(bar->value(), 3);
            QCOMPARE(percentage->text(), "3%");
        });
        updates.check();
        QVERIFY(!updates.is_busy());
        QVERIFY(check->isVisible());
        QVERIFY(!bar->isVisible() && !percentage->isVisible() && !cancel->isVisible());
        dialog->reject();
    }

    void overlay_rows_follow_save_and_cancel() {
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        for (const auto button : {QDialogButtonBox::Cancel, QDialogButtonBox::Save}) {
            desktop.trigger("settings");
            auto *dialog = desktop.window->findChild<QDialog *>("settings");
            QVERIFY(dialog);
            auto *section = dialog->findChild<QAbstractButton *>("settings_appearance_category");
            QVERIFY(section);
            section->click();
            auto *slider = dialog->findChild<QSlider *>("overlay_rows");
            QVERIFY(slider);
            QCOMPARE(slider->value(), 7);
            QTest::keyClick(slider, button == QDialogButtonBox::Save ? Qt::Key_End : Qt::Key_Home);
            QCOMPARE(slider->value(), button == QDialogButtonBox::Save ? 10 : 3);
            if (button == QDialogButtonBox::Save)
                capture_widget(dialog, "overlay-settings.png");
            dialog->findChild<QDialogButtonBox *>()->button(button)->click();
            QTRY_VERIFY(!desktop.window->findChild<QDialog *>("settings"));
            QCOMPARE(desktop.service->settings.value("search/overlay_rows").toInt(),
                     button == QDialogButtonBox::Save ? 10 : 7);
        }
        desktop.trigger("settings");
        auto *dialog = desktop.window->findChild<QDialog *>("settings");
        QVERIFY(dialog);
        auto *appearance = dialog->findChild<QAbstractButton *>("settings_appearance_category");
        QVERIFY(appearance);
        appearance->click();
        auto *slider = dialog->findChild<QSlider *>("overlay_rows");
        QVERIFY(slider);
        QCOMPARE(slider->value(), 10);
        dialog->reject();
        QTRY_VERIFY(!desktop.window->findChild<QDialog *>("settings"));
        for (int index = 0; index < 11; ++index) {
            app_record record;
            record.path = desktop.application_file(QString("motion-suite-%1").arg(index));
            record.name = QString("Motion suite %1").arg(index);
            QVERIFY(!record.path.isEmpty());
            desktop.service->save_application(std::move(record));
        }
        QTRY_COMPARE(desktop.service->catalog().applications.size(), 11);
        desktop.window->show_overlay();
        QWidget *overlay = nullptr;
        for (auto *widget : QApplication::topLevelWidgets())
            if (widget->objectName() == "search_overlay")
                overlay = widget;
        QVERIFY(overlay);
        auto *input = overlay->findChild<QLineEdit *>("overlay_search_input");
        auto *results = overlay->findChild<SearchResults *>();
        QVERIFY(input);
        QVERIFY(results);
        // A short panel may have enough space at its initial position, but a full list may not.
        const auto available = overlay->screen()->availableGeometry();
        overlay->move(overlay->x(), qMax(available.top(), available.bottom() - overlay->height() + 1));
        input->setText("Motion suite");
        QTRY_COMPARE(results->model()->rowCount(), 11);
        QCOMPARE(results->property("preferred_height").toInt(),
                 10 * appearance::scaled(desktop.service->settings, 60) + 4);
        QTRY_VERIFY_WITH_TIMEOUT(overlay->geometry().bottom() <= available.bottom(), 1000);
        for (int i = 0; i < 10; ++i)
            QTest::keyClick(input, Qt::Key_Down);
        QCOMPARE(results->currentIndex().row(), 10);
        const auto row = results->visualRect(results->currentIndex());
        QVERIFY(available.contains(results->viewport()->mapToGlobal(row.center())));
        capture_widget(overlay, "overlay.png");
    }
};

QTEST_MAIN(DesktopMotionTest)
#include "desktop_motion_test.moc"
