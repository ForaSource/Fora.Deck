#include <algorithm>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QFutureWatcher>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QMimeDatabase>
#include <QPainter>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSignalSpy>
#include <QSlider>
#include <QSpinBox>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QStyledItemDelegate>
#include <QStyleOptionViewItem>
#include <QTabBar>
#include <QTranslator>
#include <QTreeWidget>
#include <QtTest>
#include <QWheelEvent>

#include "appearance.h"
#include "ContentModels.h"
#include "ContentOcr.h"
#include "desktop_fixture.h"
#include "file_manager_fixture.h"
#include "PathHelpers.h"
#include "PluginApi.h"
#include "search_preview.h"
#include "SearchResults.h"

class DesktopFileTest : public QObject {
    Q_OBJECT

    static QWidget *show_overlay(TestDesktop &desktop) {
        desktop.window->show_overlay();
        for (auto *window : QApplication::topLevelWidgets())
            if (window->objectName() == "search_overlay" && window->isVisible())
                return window;
        return nullptr;
    }

public:
    static void initMain() { qputenv("QT_QPA_PLATFORM", "offscreen"); }

private slots:
    void initTestCase() {
        QCOMPARE(QGuiApplication::platformName(), QString("offscreen"));
        qApp->setStyle("Fusion");
        qApp->setApplicationDisplayName("Fora.Deck");
        qApp->setAttribute(Qt::AA_DontUseNativeDialogs);
    }

    void failed_profile_creation_stops_before_settings_and_service() {
        struct directory_stub {
            bool valid;
            QString result;
            bool isValid() const { return valid; }
            QString path() const { return result; }
        };
        int opened = 0;
        const auto open_profile = [&](const directory_stub &directory) {
            const auto path = checked_fixture_path(directory);
            ++opened;
            return path;
        };
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, open_profile({false, "unusable"}));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, open_profile({true, {}}));
        QCOMPARE(opened, 0);
        QCOMPARE(open_profile({true, "fixture"}), QString("fixture"));
        QCOMPARE(opened, 1);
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
        const QDir folder(desktop.file_root);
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

    void empty_search_explanations_fit_both_windows() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        service.settings.setValue("appearance/text_scale", 200);
        emit service.appearance_changed();
        desktop.window->resize(780, 740);
        desktop.enable_file_search();
        auto *input = desktop.window->findChild<QLineEdit *>("search_input");
        auto *library = desktop.window->findChild<SearchResults *>("file_list");
        auto *overlay = show_overlay(desktop);
        QVERIFY(overlay && input && library);
        auto *quick = overlay->findChild<SearchResults *>();
        auto *query = overlay->findChild<QLineEdit *>("overlay_search_input");
        QVERIFY(quick && query);
        QStringList tags;
        for (int i = 0; i < 10; ++i)
            tags.append(QString("#project-unknown-%1").arg(i));
        const auto text = tags.join(' ');
        const auto explanation = SearchQuery(text).tag_hint({});
        QVERIFY(!explanation.isEmpty());
        input->setText(text);
        query->setText(text);
        const auto fits = [&](SearchResults *view, int padding) {
            const auto index = view->model()->index(0, 0);
            const auto area = view->visualRect(index);
            if (index.data().toString() != explanation || area.width() <= padding)
                return false;
            const auto needed = view->fontMetrics().boundingRect(QRect(0, 0, area.width() - padding, 10000),
                                                                 Qt::TextWordWrap, explanation);
            return needed.height() <= area.height();
        };
        QTRY_VERIFY(fits(library, 24));
        QTRY_VERIFY(fits(quick, 32));
        const auto narrow_height = library->visualRect(library->model()->index(0, 0)).height();
        desktop.window->resize(2200, 1000);
        QTRY_VERIFY(library->visualRect(library->model()->index(0, 0)).height() < narrow_height);
        QTRY_VERIFY(fits(library, 24));
        desktop.window->resize(780, 740);
        QTRY_VERIFY(fits(library, 24));
        QCOMPARE(input->text(), text);
        QCOMPARE(query->text(), text);
        service.set_file_target(file_search_target::ocr);
        quick->set_quick_target(file_search_target::ocr);
        input->setText("LNK2019");
        query->setText(input->text());
        for (auto *view : {library, quick}) {
            QTRY_COMPARE(view->model()->index(0, 0).data().toString(),
                         service.empty_search_hint(file_search_target::ocr, input->text()));
            QTRY_VERIFY(view->visualRect(view->model()->index(0, 0)).height() < narrow_height);
        }
    }

    void search_explanation_contrast_data() {
        QTest::addColumn<QString>("theme");
        for (const auto *name : {"light", "dark"})
            QTest::newRow(name) << QString(name);
    }

    void search_explanation_contrast() {
        QFETCH(QString, theme);
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        service.settings.setValue("appearance/theme", theme);
        emit service.appearance_changed();
        desktop.enable_file_search();
        service.set_file_target(file_search_target::ocr);
        auto *input = desktop.window->findChild<QLineEdit *>("search_input");
        auto *list = desktop.window->findChild<SearchResults *>("file_list");
        auto *overlay = show_overlay(desktop);
        QVERIFY(overlay && list && input);
        auto *query = overlay->findChild<QLineEdit *>("overlay_search_input");
        auto *quick = overlay->findChild<SearchResults *>();
        QVERIFY(query && quick);
        quick->set_quick_target(file_search_target::ocr);
        for (auto *field : {input, query})
            field->setText("LNK2019");
        const auto expected = service.empty_search_hint(file_search_target::ocr, input->text());
        for (auto *view : {quick, list}) {
            QTRY_COMPARE(view->model()->index(0, 0).data().toString(), expected);
            QStyleOptionViewItem option;
            option.initFrom(view);
            option.state = QStyle::State_None;
            option.rect = QRect(0, 0, 720, 140);
            // The stylesheet can turn a placeholder into half-transparent text. Measure actual painted pixels.
            const auto background = QApplication::palette().color(QPalette::Base);
            QImage image(option.rect.size(), QImage::Format_RGB32);
            image.fill(background);
            QPainter painter(&image);
            view->itemDelegate()->paint(&painter, option, view->model()->index(0, 0));
            painter.end();
            double contrast = 1;
            for (int y = 0; y < image.height(); ++y)
                for (int x = 0; x < image.width(); ++x) {
                    const auto pixel = image.pixelColor(x, y);
                    if (pixel != background)
                        contrast = qMax(contrast, foradeck::plugin_api::contrast(background, pixel));
                }
            QVERIFY2(contrast >= 4.5, qPrintable(view->objectName() + " contrast " + QString::number(contrast)));
        }
    }

    void file_toolbar_stays_stable_when_scrolling_and_switching_views() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        desktop.enable_file_search();
        const auto path = desktop.file("toolbar-size.txt", "notes");
        QVERIFY(!path.isEmpty());
        service.files->save_files({path}, &service, [](const auto &result) { QCOMPARE(result.added.size(), 1); });
        QTRY_VERIFY(!service.profile_busy());
        auto *input = desktop.window->findChild<QLineEdit *>("search_input");
        auto *area = desktop.window->findChild<QScrollArea *>("file_workspace");
        auto *view = desktop.window->findChild<SearchResults *>("file_list");
        auto *cards = desktop.window->findChild<QListView *>("file_cards");
        auto *save = desktop.window->findChild<QPushButton *>("save_search");
        QVERIFY(input && area && view && cards && save);
        input->setText("toolbar-size.txt");
        QTRY_COMPARE(view->result_count(), 1);
        auto *presentation = area->findChild<QComboBox *>("file_view_mode");
        QVERIFY(presentation);
        const int threshold = area->widget()->fontMetrics().height() * 31;
        const int bar = area->verticalScrollBar()->sizeHint().width();
        // Showing a scrollbar used to change the toolbar, triggering another
        // resize from inside QScrollArea's height-for-width calculation.
        area->setFixedSize(threshold + bar / 2, 1200);
        QTRY_VERIFY(!area->verticalScrollBar()->isVisible());
        QVERIFY(!save->accessibleName().isEmpty());
        const auto label = save->text();
        area->setFixedHeight(160);
        QTRY_VERIFY(area->verticalScrollBar()->isVisible());
        QCOMPARE(save->text(), label);
        presentation->setCurrentIndex(1);
        QTRY_VERIFY(cards->isVisible());
        area->setFixedSize(threshold + bar + 150, 750);
        QTRY_VERIFY(!save->text().isEmpty());
        area->setFixedWidth(threshold - 50);
        QTRY_VERIFY(save->text().isEmpty());
        QCOMPARE(service.selected_file(), FileManager::saved_path_identity(path));
    }

    void narrow_navigation_preserves_file_search_and_saved_pane_width() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        service.settings.setValue("appearance/text_scale", 200);
        service.settings.setValue("window/navigation_width", 270);
        emit service.appearance_changed();
        desktop.window->setMinimumSize(720, 600);
        desktop.window->resize(780, 700);
        desktop.enable_file_search();
        const auto path = desktop.file("narrow-search.txt", "notes");
        QVERIFY(!path.isEmpty());
        service.files->save_files({path}, &service, [](const auto &result) { QCOMPARE(result.added.size(), 1); });
        QTRY_VERIFY(!service.profile_busy());
        auto *toggle = desktop.window->findChild<QPushButton *>("navigation_toggle");
        auto *sidebar = desktop.window->findChild<QScrollArea *>("navigation");
        auto *area = desktop.window->findChild<QScrollArea *>("file_workspace");
        auto *input = desktop.window->findChild<QLineEdit *>("search_input");
        auto *view = desktop.window->findChild<SearchResults *>("file_list");
        QVERIFY(toggle && sidebar && area && input && view);
        input->setText("narrow-search.txt");
        QTRY_COMPARE(view->result_count(), 1);
        QTRY_VERIFY(toggle->isVisible() && !sidebar->isVisible());
        QVERIFY(!toggle->accessibleName().isEmpty());
        QTRY_COMPARE(area->horizontalScrollBar()->maximum(), 0);
        const auto selected = service.selected_file();
        QVERIFY(!selected.isEmpty());
        toggle->setFocus();
        QTest::keyClick(toggle, Qt::Key_Space);
        QTRY_VERIFY(sidebar->isVisible() && !area->isVisible());
        QTest::keyClick(toggle, Qt::Key_Escape);
        QTRY_VERIFY(!sidebar->isVisible() && area->isVisible());
        QCOMPARE(input->text(), "narrow-search.txt");
        QCOMPARE(service.selected_file(), selected);
        toggle->click();
        desktop.trigger("focus_search");
        QTRY_VERIFY(!sidebar->isVisible() && area->isVisible());
        QCOMPARE(input->text(), "narrow-search.txt");
        toggle->click();
        const auto buttons = sidebar->findChildren<QPushButton *>();
        const auto files = std::ranges::find_if(
            buttons, [](const auto *button) { return button->property("navigation_section").toString() == "files"; });
        QVERIFY(files != buttons.end());
        (*files)->click();
        auto *tabs = desktop.window->findChild<QTabBar *>("my_files_tabs");
        QVERIFY(tabs && tabs->isVisible());
        QTest::keyClick(tabs, Qt::Key_Right);
        QCOMPARE(service.section(), "organizer");
        QVERIFY((*files)->isChecked());
        QTRY_VERIFY(!sidebar->isVisible() && !toggle->isChecked());
        desktop.window->resize(1700, 900);
        QTRY_VERIFY(!toggle->isVisible() && sidebar->isVisible());
        QCOMPARE(service.settings.value("window/navigation_width").toInt(), 270);
        QCOMPARE(sidebar->width(), appearance::scaled(service.settings, 270));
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
        service.files->configure(file_search_mode::selected, {desktop.file_root}, {path});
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
        auto *filter = desktop.window->findChild<QLineEdit *>("saved_files_filter");
        QVERIFY(filter && filter->isVisible());
        filter->setText("INVOICE");
        QVERIFY(!list->topLevelItem(0)->isHidden());
        filter->setText("missing-record");
        QVERIFY(list->topLevelItem(0)->isHidden());
        QVERIFY(service.selected_file().isEmpty());
        QVERIFY(!(*remove)->isEnabled());
        filter->clear();
        QVERIFY(!list->topLevelItem(0)->isHidden());
        list->setCurrentItem(list->topLevelItem(0));
        QVERIFY((*remove)->isEnabled());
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

    void legacy_saved_link_requires_local_drive_confirmation() {
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        const auto path = desktop.file("legacy.txt", "legacy");
        QVERIFY(!path.isEmpty());
        desktop.service->settings.setValue("files/saved", QStringList{path});
        desktop.service->settings.sync();
        desktop.reopen();
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        const auto key = FileManager::saved_path_identity(path);
        QVERIFY(service.files->saved_path_keys().contains(key));
        QVERIFY(!service.files->saved_volume_bindings().contains(key));
        for (const auto answer : {QMessageBox::Cancel, QMessageBox::Yes}) {
            QObject scope;
            bool shown = false;
            QTimer::singleShot(0, &scope, [&] {
                auto *box = desktop.window->findChild<QMessageBox *>("confirm_saved_drive");
                QVERIFY(box);
                shown = box->property("foradeckPluginProtected").toBool() &&
                        box->defaultButton() == box->button(QMessageBox::Cancel) &&
                        box->text().contains(QDir::toNativeSeparators(path));
                box->button(answer)->click();
            });
            QCOMPARE(search_preview::confirm_saved_drive(service, path, desktop.window.get()),
                     answer == QMessageBox::Yes);
            QVERIFY(shown);
            QCOMPARE(service.files->saved_volume_bindings().contains(key), answer == QMessageBox::Yes);
        }
        const auto device = service.files->saved_volume_bindings().value(key).toStringList().last();
        QCOMPARE(service.settings.value("files/saved_volumes").toMap().contains(key), !device.startsWith("session:"));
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
        desktop.service->settings.setValue("files/mode", "selected");
        desktop.service->settings.setValue("files/roots", QStringList{desktop.file_root});
        desktop.index_fixture(desktop.file_root);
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
        // The first result can arrive before the scan has published the final source list.
        QTRY_VERIFY(!service.files->indexing_names());
        QCOMPARE(service.files->sources().size(), 1);
        QCOMPARE(FileManager::saved_path_identity(service.files->sources().front().root),
                 FileManager::saved_path_identity(root));
        QCOMPARE(input->text(), "fixture");
        QCOMPARE(service.selected_file(), FileManager::saved_path_identity(root + "/fixture-chosen.txt"));
        input->setText("LNK2019");
        QTRY_COMPARE(results->model()->index(0, 0).data().toString(),
                     QCoreApplication::translate("Fora.Deck", "No matches. Text recognition in images is off."));
        QCOMPARE(input->text(), "LNK2019");
        input->setText("fixture");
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

    void screenshot_to_attachment_data() {
        QTest::addColumn<bool>("from_empty_search");
        QTest::newRow("one-folder-setup") << false;
        QTest::newRow("enable-from-quick-search") << true;
    }

    void screenshot_to_attachment() {
        QFETCH(bool, from_empty_search);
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
        if (!from_empty_search)
            dialog->findChild<QCheckBox *>("setup_ocr")->click();
        dialog->findChild<QPushButton *>("setup_connect")->click();
        if (from_empty_search) {
            auto *window = show_overlay(desktop);
            QVERIFY(window);
            auto *quick_input = window->findChild<QLineEdit *>("overlay_search_input");
            auto *results = window->findChild<SearchResults *>();
            auto *enable = window->findChild<QPushButton *>("setup_empty_search");
            QVERIFY(quick_input && results && enable);
            const auto library_source = service.file_target();
            results->set_quick_target(file_search_target::ocr);
            quick_input->setText(input->text());
            QTRY_VERIFY(enable->isVisible());
            QTRY_COMPARE(enable->text(), QCoreApplication::translate("Fora.Deck", "Enable OCR for this folder…"));
            capture_widget(window, "enable-search-ocr.png");
            // Let Qt activate the modal before dismissing it, as it would for interactive input.
            const auto setup = [=] { return window->findChild<QDialog *>("file_search_setup"); };
            QTest::mouseClick(enable, Qt::LeftButton);
            QTRY_VERIFY(setup() && setup()->isActiveWindow());
            auto *path = setup()->findChild<QLineEdit *>("setup_folder");
            auto *recognize = setup()->findChild<QCheckBox *>("setup_ocr");
            QVERIFY(path && recognize && recognize->isChecked());
            QCOMPARE(normalized_path(path->text()), normalized_path(root));
            QVERIFY(!service.files->content_available());
            path->setText(directory.path());
            QVERIFY(!recognize->isChecked());
            QVERIFY(!setup()->findChild<QPushButton *>("setup_connect")->isEnabled());
            setup()->reject();
            QTRY_VERIFY(!setup());
            QVERIFY(window->isVisible());
            QVERIFY(!service.files->content_available());
            QCOMPARE(quick_input->text(), "LNK2019");
            QTest::mouseClick(enable, Qt::LeftButton);
            QTRY_VERIFY(setup() && setup()->isActiveWindow());
            QVERIFY(setup()->property("foradeckPluginProtected").toBool());
            QVERIFY(setup()->findChild<QCheckBox *>("setup_ocr")->isChecked());
            QVERIFY(!setup()->findChild<QCheckBox *>("setup_documents")->isChecked());
            setup()->findChild<QPushButton *>("setup_connect")->click();
            QTRY_VERIFY(!setup());
            QVERIFY(window->isVisible());
            QCOMPARE(service.file_target(), library_source);
            QCOMPARE(results->file_target(), file_search_target::ocr);
            QTRY_COMPARE_WITH_TIMEOUT(results->result_count(), 3, 30000);
            QCOMPARE(quick_input->text(), "LNK2019");
            window->hide();
        }
        QTRY_VERIFY(service.files->content_available());
        const auto area = service.files->analysis_scope();
        QCOMPARE(area.roots, QStringList{FileManager::saved_path_identity(root)});
        QVERIFY(area.features.ocr && !area.features.documents && !area.features.photos && !area.features.video);
        QVERIFY(!service.files->models()->installed() && !service.files->models()->downloading());
        QTRY_COMPARE_WITH_TIMEOUT(library->result_count(), 3, 30000);
        QCOMPARE(input->text(), "LNK2019");
        if (!content_ocr::languages().contains("ru")) {
            // Calendar words, type filters and tags are not words to recognize in an image.
            for (const auto &filter : {"вчера", "скриншоты за 20 минут", "LNK2019 #работа", "LNK2019 вчера .png"})
                QCOMPARE(service.empty_search_hint(file_search_target::ocr, filter),
                         service.empty_search_hint(file_search_target::ocr, "LNK2019"));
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
        auto *overlay = show_overlay(desktop);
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
        folders->addItem(desktop.file_root);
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

    void scrolling_past_index_limits_does_not_change_the_profile_or_its_limits() {
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        desktop.trigger("settings");
        auto *dialog = desktop.window->findChild<QDialog *>("settings");
        QVERIFY(dialog);
        dialog->findChild<QPushButton *>("settings_smart_search_category")->click();
        auto *profile = dialog->findChild<QComboBox *>("processing_profile");
        auto *cpu = dialog->findChild<QSpinBox *>("limit_cpu");
        QVERIFY(profile && cpu);
        const auto scroll = [](QWidget *target) {
            QWheelEvent wheel(QPointF(5, 5), QPointF(5, 5), {}, QPoint(0, -120), Qt::NoButton, Qt::NoModifier,
                              Qt::NoScrollPhase, false);
            QApplication::sendEvent(target, &wheel);
        };
        scroll(profile);
        QCOMPARE(profile->currentData().toString(), "automatic");
        QVERIFY(!cpu->isVisible());
        profile->setCurrentIndex(profile->findData("custom"));
        QVERIFY(cpu->isVisible());
        cpu->setValue(8);
        scroll(cpu);
        QCOMPARE(cpu->value(), 8);
        dialog->findChild<QDialogButtonBox *>("settings_buttons")->button(QDialogButtonBox::Save)->click();
        QTRY_VERIFY(!desktop.window->findChild<QDialog *>("settings"));
        const auto options = desktop.service->files->processing_options();
        QCOMPARE(options.mode, processing_budget::profile::custom);
        QCOMPARE(options.custom.cpu, 8);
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

    void unavailable_content_folder_allows_revocation_but_requires_new_approval() {
        QTemporaryDir directory(QDir::current().filePath("volume-consent-XXXXXX"));
        QVERIFY(directory.isValid());
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        const auto open = [&] {
            desktop.trigger("settings");
            auto *dialog = desktop.window->findChild<QDialog *>("settings");
            if (dialog)
                if (auto *category = dialog->findChild<QPushButton *>("settings_smart_search_category")) {
                    category->click();
                    return dialog;
                }
            return static_cast<QDialog *>(nullptr);
        };
        QPointer<QDialog> dialog = open();
        QVERIFY(dialog);
        auto *limited = dialog->findChild<QCheckBox *>("smart_search_limited");
        auto *roots = dialog->findChild<QListWidget *>("smart_search_roots");
        QVERIFY(limited && roots);
        limited->setChecked(true);
        roots->addItem(directory.path());
        dialog->findChild<QDialogButtonBox *>("settings_buttons")->button(QDialogButtonBox::Save)->click();
        QTRY_VERIFY(!dialog);
        QTRY_VERIFY(service.files->content_available());
        const auto volumes = service.settings.value("content/volumes").toMap();
        QVERIFY(!volumes.isEmpty());
        for (const bool enable : {false, true}) {
            dialog = open();
            QVERIFY(dialog);
            roots = dialog->findChild<QListWidget *>("smart_search_roots");
            auto *enabled = dialog->findChild<QCheckBox *>("smart_search_enabled");
            QVERIFY(roots && roots->count() == 1 && enabled && enabled->isChecked() != enable);
            roots->item(0)->setData(Qt::UserRole, "other");
            enabled->click();
            dialog->findChild<QDialogButtonBox *>("settings_buttons")->button(QDialogButtonBox::Save)->click();
            if (enable) {
                QVERIFY(dialog && dialog->isVisible());
                auto *error = dialog->findChild<QLabel *>("settings_error");
                QVERIFY(error && error->isVisible() && error->text().contains("Folder unavailable or drive changed"));
            } else {
                QTRY_VERIFY(!dialog);
            }
            QVERIFY(!service.settings.value("content/enabled", true).toBool());
            QCOMPARE(service.settings.value("content/volumes").toMap(), volumes);
            QVERIFY(!service.files->content_available());
        }
    }

    void default_content_access_stays_with_its_profile_data() {
        QTest::addColumn<QString>("mode");
        QTest::newRow("basic") << QString("basic");
        QTest::newRow("full") << QString("full");
    }

    void default_content_access_stays_with_its_profile() {
        QFETCH(QString, mode);
        FileManagerFixture sources;
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        desktop.trigger("settings");
        QPointer<QDialog> dialog = desktop.window->findChild<QDialog *>("settings");
        QVERIFY(dialog);
        dialog->findChild<QPushButton *>("settings_files_category")->click();
        auto *choice = dialog->findChild<QComboBox *>("file_search_mode");
        QVERIFY(choice);
        QVERIFY(!dialog->findChild<QWidget *>("settings_smart_search"));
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
        DesktopService copy(nullptr, checked_fixture_path(moved), moved.filePath("library.sqlite"), {},
                            fixture_environment());
        install_fixture_monitor(copy);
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
        QVERIFY(photos.isValid());
        TestDesktop desktop;
        QTRY_VERIFY(desktop.service->is_ready());
        auto &settings = desktop.service->settings;
        settings.setValue("files/mode", "selected");
        settings.setValue("files/roots", QStringList{desktop.file_root});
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

    void file_search_folders_only_remove_selected_entries() {
        TestDesktop desktop;
        auto &service = *desktop.service;
        QTRY_VERIFY(service.is_ready());
        const QStringList roots{desktop.file_root};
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
        auto *toggle = dialog->findChild<QPushButton *>("show_index_diagnostics");
        QVERIFY(toggle && toggle->isVisible());
        QVERIFY(!details->isVisible());
        section->setFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(section->hasFocus(), 2000);
        for (int i = 0; i < 20 && !toggle->hasFocus(); ++i) {
            QVERIFY(dialog->focusWidget());
            QTest::keyClick(dialog->focusWidget(), Qt::Key_Tab);
            QCoreApplication::processEvents();
        }
        QVERIFY(toggle->hasFocus());
        QTest::keyClick(toggle, Qt::Key_Space);
        QTRY_VERIFY(details->isVisible() && details->hasFocus());
        auto *viewport = page->viewport();
        const auto visible_height = [=] {
            const QRect rect(details->mapTo(viewport, QPoint{}), details->size());
            return viewport->rect().intersected(rect).height();
        };
        QTRY_COMPARE_WITH_TIMEOUT(visible_height(), qMin(details->height(), viewport->height()), 1000);
    }
};

QTEST_MAIN(DesktopFileTest)
#include "desktop_file_test.moc"
