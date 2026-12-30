#include <atomic>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QElapsedTimer>
#include <QFile>
#include <QFutureWatcher>
#include <QHoverEvent>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QListWidget>
#include <QMenu>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollArea>
#include <QScrollBar>
#include <QSemaphore>
#include <QSettings>
#include <QTemporaryDir>
#include <QTimeZone>
#include <QToolButton>
#include <QTranslator>
#include <QTreeWidget>
#include <QtTest>
#include <stdexcept>

#include "appearance.h"
#include "attachments.h"
#include "content_search_fixture.h"
#include "ContentDocuments.h"
#include "ContentModels.h"
#include "ContentOcr.h"
#include "ContentVideo.h"
#include "desktop_fixture.h"
#include "DesktopService.h"
#include "FileQuery.h"
#include "MainWindow.h"
#include "NotificationBanner.h"
#include "PlatformIntegration.h"
#include "PluginPresentation.h"
#include "search_preview.h"
#include "SearchOverlay.h"
#include "SearchResults.h"

namespace {
bool write_file(const QString &path, const QByteArray &text) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(text) == text.size();
}

class SearchFixture {
    QTemporaryDir directory{QDir::current().filePath("result-test-XXXXXX")};

public:
    const QString root = checked_fixture_path(directory) + "/files";
    std::unique_ptr<DesktopService> service;
    std::unique_ptr<MainWindow> window;
    explicit SearchFixture(int scale = qEnvironmentVariableIntValue("FORADECK_TEST_SCALE"),
                           desktop_environment environment = fixture_environment()) {
        if (!QDir().mkpath(root))
            throw std::runtime_error("Cannot create the temporary search folder");
        QSettings settings(directory.filePath("settings.ini"), QSettings::IniFormat);
        settings.setValue("onboarding/completed", false);
        settings.setValue("shortcuts/global", "");
        settings.setValue("shortcuts/overlay", "");
        settings.setValue("appearance/animations", false);
        settings.setValue("appearance/theme", qEnvironmentVariable("FORADECK_TEST_THEME", "dark"));
        settings.setValue("appearance/text_scale", scale > 0 ? scale : 100);
        settings.sync();
        if (settings.status() != QSettings::NoError)
            throw std::runtime_error("Cannot initialize the temporary search profile");
        service =
            std::make_unique<DesktopService>(nullptr, checked_fixture_path(directory),
                                             directory.filePath("library.sqlite"), nullptr, std::move(environment));
        install_fixture_monitor(*service);
        window = std::make_unique<MainWindow>(*service);
        window->resize(appearance::scaled(settings, 1280), appearance::scaled(settings, 800));
        window->show();
    }
    void configure(bool ocr = false) {
        content_settings options{true, {root}};
        options.features.photos = false;
        options.features.video = false;
        options.features.ocr = ocr;
        service->files->configure(file_search_mode::selected, {root}, {}, options);
        service->set_searching_files(true);
    }
    SearchOverlay *show_overlay() {
        window->show_overlay();
        for (auto *widget : QApplication::topLevelWidgets())
            if (auto *overlay = qobject_cast<SearchOverlay *>(widget); overlay && overlay->isVisible())
                return overlay;
        return nullptr;
    }
};

void capture(QWidget *widget, const QString &name) {
    const auto directory = qEnvironmentVariable("FORADECK_TEST_CAPTURES");
    if (!directory.isEmpty())
        QVERIFY(widget->grab().save(QDir(directory).filePath(name)));
}

QAction *quick_option(SearchOverlay *overlay, const QString &name) {
    auto *button = overlay->findChild<QToolButton *>("quick_options");
    if (button && button->menu())
        for (auto *action : button->menu()->actions())
            if (action->objectName() == name)
                return action;
    return nullptr;
}
}

class SearchResultsTest final : public QObject {
    Q_OBJECT
public:
    static void initMain() { qputenv("QT_QPA_PLATFORM", "offscreen"); }

private slots:
    void name_only_results_never_become_open_or_attachment_actions() {
        file_match match;
        match.name = "report.zip";
        match.path = "/project/report.zip";
        match.extension = "zip";
        for (const bool compact : {true, false}) {
            const auto result = search_results::file_entry(match, compact);
            QCOMPARE(result.type, search_entry::kind::indexed_name);
            QCOMPARE(result.title, match.name);
            QVERIFY(result.is_file_result());
            QVERIFY(result.reveal_only());
            QVERIFY(!result.is_file());
            QVERIFY(!result.match_detail.isEmpty());
            auto saved = match;
            saved.saved = true;
            saved.extension = "pdf";
            saved.excerpt = "stale";
            saved.moment_ms = 25;
            const auto restricted = search_results::file_entry(saved, compact);
            QVERIFY(restricted.reveal_only());
            QVERIFY(restricted.excerpt.isEmpty());
            QVERIFY(restricted.moments.isEmpty());
            saved.extension.clear();
            QVERIFY(!search_results::file_entry(saved, compact).is_file());
            auto folder = match;
            folder.directory = true;
            const auto directory = search_results::file_entry(folder, compact);
            QCOMPARE(directory.type, search_entry::kind::directory);
            QVERIFY(directory.reveal_only() && directory.is_file_result() && !directory.is_file());
            QVERIFY(directory.extension.isEmpty());
            search_entry direct{search_entry::kind::directory, "source", "/project/source"};
            QVERIFY(direct.is_file_result() && !direct.reveal_only());
            search_entry application{search_entry::kind::application, "Editor", "/app/editor"};
            QVERIFY(!application.is_file_result() && !application.reveal_only());
        }
    }

    void completing_a_filter_changes_only_the_current_token() {
        const QString query = "trip  (vid OR audio:) #work";
        const auto hint = search_query::suggest_file_filter(query, query.indexOf("vid") + 3);
        QCOMPARE(hint.value, QString("video:"));
        QVERIFY(!hint.description.isEmpty());
        auto edited = query;
        edited.replace(hint.span.start, hint.span.length, hint.value);
        QCOMPARE(edited, QString("trip  (video: OR audio:) #work"));
        for (const auto &text : QStringList{"#vid", "-#vid", "\"vid\"", "name:vid", "@vid"})
            QVERIFY(search_query::suggest_file_filter(text, text.size()).value.isEmpty());
        const auto size = search_query::suggest_file_filter("size:", 5);
        QVERIFY(size.value.startsWith("size:"));
        QVERIFY(size.description.contains("GiB"));
    }

    void removing_a_recognized_condition_preserves_the_remaining_filters() {
        using namespace search_query;
        const QDateTime now(QDate(2024, 3, 1), QTime(12, 0), QTimeZone::utc());
        const QString query = "Videos  larger than  5 GB  \"Order #452\" #work";
        const auto plan = parse_file_expression(query, now);
        QCOMPARE(plan.filters.size(), 3);
        QVERIFY(plan.filters[0].inferred && plan.filters[1].inferred);
        QVERIFY(!plan.filters[2].inferred);
        QCOMPARE(plan.filters[1].span.text(query), QString("larger than  5 GB"));
        QCOMPARE(plan.filters[1].value, QString(">5GB"));
        const auto smaller = parse_file_expression(plan.without_filter(plan.filters[1].span.start), now);
        QCOMPARE(smaller.filters.size(), 2);
        QCOMPARE(smaller.filters[0].field, file_field::video);
        QCOMPARE(smaller.filters[1].value, QString("work"));
        QCOMPARE(smaller.branches.first().text, QString("\"Order #452\""));
        QCOMPARE(plan.without_filters(), QString("\"Order #452\""));

        const QString spoken = "Видео за последний месяц, где мы обсуждали экзамены";
        const auto dated = parse_file_expression(spoken, now);
        QCOMPARE(dated.filters.size(), 2);
        QCOMPARE(dated.filters[1].period.label, QString("за последний месяц"));
        const auto undated = parse_file_expression(dated.without_filter(dated.filters[1].span.start), now);
        QCOMPARE(undated.filters.size(), 1);
        QCOMPARE(undated.filters[0].field, file_field::video);
        QCOMPARE(undated.branches.first().text, QString("мы обсуждали экзамены"));
        QVERIFY(undated.describes(file_field::video));
        const auto conflict = parse_file_expression("audio: Videos larger than 5 GB", now);
        QVERIFY(conflict.conflicting());
        QCOMPARE(conflict.filters.size(), 3);
        QVERIFY(!conflict.filters.first().inferred && conflict.filters[1].inferred);
        const auto fixed = parse_file_expression(conflict.without_filter(conflict.filters[1].span.start), now);
        QVERIFY(!fixed.conflicting());
        QVERIFY(fixed.uses(file_field::audio) && fixed.uses(file_field::size));
    }

    void content_hints_require_a_description_in_the_same_branch() {
        using namespace search_query;
        const QDateTime now(QDate(2024, 3, 1), QTime(12, 0), QTimeZone::utc());
        const auto spoken = parse_file_expression("Видео за последний месяц, где мы обсуждали экзамены", now);
        QVERIFY(spoken.describes(file_field::video));
        QVERIFY(!spoken.describes(file_field::document));
        for (const auto &query : QStringList{"Videos larger than 5 GB", "video: вчера #work", "video: *.mp4",
                                             "NOT video: exams", "video: OR document: exams", "\"video: exams\""}) {
            const auto plan = parse_file_expression(query, now);
            QVERIFY2(plan.valid(), qPrintable(query));
            QVERIFY2(!plan.describes(file_field::video), qPrintable(query));
        }
    }

    void initTestCase() {
        QCOMPARE(QGuiApplication::platformName(), QString("offscreen"));
        qApp->setStyle("Fusion");
    }

    void cleanup() { QApplication::clipboard()->clear(); }

#ifndef Q_OS_WIN
    void settings_keep_redirected_exclusions_without_granting_a_link_target() {
        SearchFixture fixture;
        auto &service = *fixture.service;
        QTRY_VERIFY(service.is_ready());
        const auto original = fixture.root + "/private";
        const auto other = fixture.root + "/target";
        QVERIFY(QDir().mkpath(other));
        QVERIFY(QFile::link(other, original));
        const QStringList redirected{original};
        for (const auto &key : {"files/roots", "files/exclusions", "files/hidden_recent"})
            service.settings.setValue(key, redirected);
        auto *action = fixture.window->findChild<QAction *>("settings");
        QVERIFY(action);
        action->trigger();
        auto *dialog = fixture.window->findChild<QDialog *>("settings");
        QVERIFY(dialog);
        auto *section = dialog->findChild<QAbstractButton *>("settings_files_category");
        QVERIFY(section);
        section->click();
        auto *roots = dialog->findChild<QListWidget *>("file_search_roots");
        auto *buttons = dialog->findChild<QDialogButtonBox *>("settings_buttons");
        QVERIFY(roots && buttons);
        buttons->button(QDialogButtonBox::Save)->click();
        QVERIFY(dialog->isVisible());
        QCOMPARE(service.settings.value("files/roots").toStringList(), redirected);
        roots->clear();
        roots->addItem(fixture.root);
        buttons->button(QDialogButtonBox::Save)->click();
        QTRY_VERIFY(!fixture.window->findChild<QDialog *>("settings"));
        QCOMPARE(service.settings.value("files/roots").toStringList(), QStringList{fixture.root});
        QCOMPARE(service.settings.value("files/exclusions").toStringList(), redirected);
        QCOMPARE(service.settings.value("files/hidden_recent").toStringList(), redirected);

        service.setup_file_search(fixture.window.get());
        auto *setup = fixture.window->findChild<QDialog *>("file_search_setup");
        QVERIFY(setup);
        auto *path = setup->findChild<QLineEdit *>("setup_folder");
        auto *replace = setup->findChild<QCheckBox *>("setup_replace");
        auto *apply = setup->findChild<QPushButton *>("setup_connect");
        auto *notice = setup->findChild<NotificationBanner *>();
        QVERIFY(path && replace && apply && notice);
        path->setText(other);
        replace->setChecked(true);
        QVERIFY(apply->isEnabled());
        apply->click();
        QTRY_VERIFY(notice->isVisible());
        QVERIFY(setup->isVisible());
        QCOMPARE(service.settings.value("files/roots").toStringList(), QStringList{fixture.root});
        QCOMPARE(service.settings.value("files/exclusions").toStringList(), redirected);
    }
#endif

    void disabled_ocr_keeps_query_and_hides_name_matches() {
        SearchFixture fixture;
        QTRY_VERIFY(fixture.service->is_ready());
        QVERIFY(write_file(fixture.root + "/chosen-name.txt", "name only"));
        fixture.configure();
        auto *input = fixture.window->findChild<QLineEdit *>("search_input");
        auto *list = fixture.window->findChild<SearchResults *>("file_list");
        QVERIFY(input && list);
        input->setText("chosen-name");
        QTRY_COMPARE(list->result_count(), 1);
        fixture.service->set_file_target(file_search_target::ocr);
        const auto hint = fixture.service->empty_search_hint(file_search_target::ocr, input->text());
        QVERIFY(hint.contains("off"));
        QTRY_COMPARE(list->model()->index(0, 0).data().toString(), hint);
        QCOMPARE(list->result_count(), 0);
        QCOMPARE(input->text(), QString("chosen-name"));
        auto *setup = fixture.window->findChild<QPushButton *>("setup_empty_search");
        QVERIFY(setup && setup->isVisible());
        auto *overlay = fixture.show_overlay();
        QVERIFY(overlay);
        auto *quick = overlay->findChild<SearchResults *>();
        auto *query = overlay->findChild<QLineEdit *>("overlay_search_input");
        auto *connect = overlay->findChild<QPushButton *>("setup_empty_search");
        QVERIFY(quick && query && connect);
        QVERIFY(quick->mixed_search());
        quick->set_quick_target(file_search_target::ocr);
        query->setText(input->text());
        QTRY_COMPARE(quick->model()->index(0, 0).data().toString(), hint);
        for (const auto &filter : QStringList{"today", "*.txt"}) {
            input->setText(filter);
            query->setText(filter);
            const auto reason = fixture.service->empty_search_hint(file_search_target::ocr, filter);
            QTRY_COMPARE(quick->model()->index(0, 0).data().toString(), reason);
            QTRY_COMPARE(list->model()->index(0, 0).data().toString(), reason);
            QCOMPARE(list->result_count(), 0);
            QCOMPARE(quick->result_count(), 0);
        }
        for (const bool immediate : {true, false}) {
            QVERIFY(connect->isVisible());
            connect->click();
            auto *dialog = overlay->findChild<QDialog *>("file_search_setup");
            QVERIFY(dialog);
            if (!immediate)
                QTRY_VERIFY(dialog->isActiveWindow());
            dialog->reject();
            QTRY_VERIFY(!overlay->findChild<QDialog *>("file_search_setup"));
            QCOMPARE(query->text(), input->text());
            QVERIFY(overlay->isVisible());
            QTRY_VERIFY(query->hasFocus());
        }
    }

    void rejected_replacement_clears_the_excerpt_in_both_windows() {
        SearchFixture fixture;
        auto &service = *fixture.service;
        QTRY_VERIFY(service.is_ready());
        const auto report = fixture.root + "/report.txt";
        QVERIFY(write_file(report, "Server unavailable"));
        fixture.configure();
        QTRY_COMPARE_WITH_TIMEOUT(service.files->analysis_progress().ready, 1, 15000);
        auto *input = fixture.window->findChild<QLineEdit *>("search_input");
        auto *list = fixture.window->findChild<SearchResults *>("file_list");
        QVERIFY(input && list);
        input->setText("Server");
        auto *overlay = fixture.show_overlay();
        QVERIFY(overlay);
        auto *quick = overlay->findChild<SearchResults *>();
        auto *query = overlay->findChild<QLineEdit *>("overlay_search_input");
        QVERIFY(quick && query);
        query->setText(input->text());
        for (auto *results : {list, quick})
            QTRY_VERIFY(results->selected_file_entry().excerpt.contains("Server"));
        QVERIFY(write_file(report, "MZ renamed executable"));
        for (auto *results : {list, quick}) {
            QTRY_COMPARE_WITH_TIMEOUT(results->result_count(), 0, 5000);
            QVERIFY(results->selected_file_entry().excerpt.isEmpty());
        }
        QVERIFY(write_file(report, "Server restored"));
        for (auto *results : {list, quick})
            QTRY_VERIFY_WITH_TIMEOUT(results->selected_file_entry().excerpt.contains("restored"), 10000);
        QCOMPARE(input->text(), QString("Server"));
        QCOMPARE(query->text(), input->text());
    }

    void image_excerpt_excludes_unrelated_ocr_lines() {
        file_match match;
        match.extension = "png";
        match.context = "Build output\n\nError LNK2019 in Server\n\n1 error 0 warnings";
        match.excerpt = match.context.simplified();
        match.text_position = 3;
        const auto start = static_cast<int>(match.context.indexOf("LNK2019"));
        match.highlights = {{start, 7}};
        for (const bool compact : {false, true}) {
            const auto row = search_results::file_entry(match, compact);
            QCOMPARE(row.excerpt, QString("Error LNK2019 in Server"));
            QVERIFY(row.match_detail.startsWith(row.excerpt));
            QVERIFY(!row.match_detail.contains("warnings"));
            QCOMPARE(row.context, match.context);
            QCOMPARE(row.highlights, match.highlights);
            QCOMPARE(row.text_position, 3);
        }
        match.context.replace("in Server", "in\nServer");
        match.highlights.append({static_cast<int>(match.context.indexOf("Server")), 6});
        QCOMPARE(search_results::file_entry(match).excerpt, QString("Error LNK2019 in Server"));
        match.extension = "txt";
        QCOMPARE(search_results::file_entry(match).excerpt, match.excerpt);
        match.extension = "png";
        match.context = "LNK2019 " + QString(400, 'x');
        match.excerpt = match.context.left(198) + QChar(0x2026);
        match.highlights = {{0, 7}};
        QCOMPARE(search_results::file_entry(match).excerpt, match.excerpt);
    }

    void matching_text_precedes_long_names() {
        SearchFixture fixture;
        QTRY_VERIFY(fixture.service->is_ready());
        for (const auto &type : {"Client", "Editor", "Server"}) {
            const auto path = fixture.root + "/" + QString("same-long-name-").repeated(7) + type + ".txt";
            QVERIFY(write_file(path, QByteArray("Intro ").repeated(55) + "\nError LNK2019 in " + type + "\n" +
                                         QByteArray("continuation ").repeated(70)));
        }
        fixture.configure();
        QTRY_COMPARE_WITH_TIMEOUT(fixture.service->files->analysis_progress().ready, 3, 15000);
        auto *input = fixture.window->findChild<QLineEdit *>("search_input");
        auto *list = fixture.window->findChild<SearchResults *>("file_list");
        QVERIFY(input && list);
        input->setText("LNK2019");
        QTRY_COMPARE(list->result_count(), 3);
        QVERIFY(list->isColumnHidden(1));
        QVERIFY(list->isColumnHidden(2));
        list->setCurrentIndex(list->model()->index(1, 0));
        const auto selected = list->selected_file_entry();
        QCOMPARE(selected.text_position, 2);
        QCOMPARE(selected.highlights.size(), 1);
        const auto [start, length] = selected.highlights.first();
        QCOMPARE(selected.context.mid(start, length), QString("LNK2019"));
        QVERIFY(selected.context.size() > selected.excerpt.size());
        auto *context = fixture.window->findChild<QPlainTextEdit *>("match_context");
        QVERIFY(context);
        QTRY_COMPARE(context->toPlainText(), selected.context);
        QCOMPARE(context->extraSelections().size(), 1);
        auto *panel = fixture.window->findChild<QWidget *>("file_details");
        QVERIFY(panel);
        auto *copy = panel->findChild<QPushButton *>("copy_excerpt");
        auto *source = panel->findChild<QPushButton *>("copy_with_source");
        QVERIFY(copy && source);
        copy->click();
        QCOMPARE(QApplication::clipboard()->text(), selected.context);
        context->setTextCursor(context->extraSelections().first().cursor);
        source->click();
        QCOMPARE(QApplication::clipboard()->text(),
                 "LNK2019\n" + QDir::toNativeSeparators(selected.path) + " · Line 2");
        search_preview::copy_excerpt(*fixture.service, selected);
        QCOMPARE(QApplication::clipboard()->text(), selected.excerpt);
        search_preview::copy_excerpt(*fixture.service, selected, true);
        QVERIFY(QApplication::clipboard()->text().contains(QDir::toNativeSeparators(selected.path)));
        capture(fixture.window.get(), "search-document.png");
        auto *overlay = fixture.show_overlay();
        QVERIFY(overlay);
        auto *quick = overlay->findChild<SearchResults *>();
        auto *query = overlay->findChild<QLineEdit *>("overlay_search_input");
        QVERIFY(quick && query);
        query->setText("LNK2019");
        QTRY_COMPARE(quick->result_count(), 3);
        capture(overlay, "search-quick.png");
        for (auto *results : {list, quick}) {
            const auto text = results->model()->index(0, 0).data().toString();
            QVERIFY(text.indexOf("LNK2019") < text.indexOf("same-long-name"));
            QVERIFY(text.contains("Line 2"));
        }
        QTest::keyClick(query, Qt::Key_Down);
        const auto chosen = quick->selected_file_entry();
        QVERIFY(!chosen.path.isEmpty());
        QTest::keyClick(query, Qt::Key_F3);
        auto *preview = overlay->findChild<QDialog *>("file_preview_dialog");
        QVERIFY(preview && preview->isVisible());
        QCOMPARE(preview->findChild<QPlainTextEdit *>("match_context")->toPlainText(), chosen.context);
        auto *presentation = fixture.service->findChild<PluginPresentation *>();
        QVERIFY(presentation);
        const QJsonObject palette{{"background", "#1c1526"},
                                  {"surface", "#2d223a"},
                                  {"text", "#f3ecfa"},
                                  {"accent", "#bc94eb"},
                                  {"accentText", "#251535"}};
        const QJsonObject surfaces{{"popups", QJsonObject{{"palette", palette}}}};
        QVERIFY(presentation->publish("custom", "ui.themes.publish", {{"theme", QJsonObject{{"surfaces", surfaces}}}})
                    .contains("result"));
        fixture.service->settings.setValue("appearance/plugin_theme", "custom");
        emit fixture.service->appearance_changed();
        QTRY_COMPARE(preview->property("foradeckPluginCaptionColor").value<QColor>(), QColor("#1c1526"));
        presentation->remove("custom");
        QTRY_VERIFY(!preview->property("foradeckPluginCaptionColor").isValid());
        QTest::keyClick(preview, Qt::Key_Escape);
        QTRY_VERIFY(!overlay->findChild<QDialog *>("file_preview_dialog"));
        QVERIFY(overlay->isVisible());
        QCOMPARE(query->text(), QString("LNK2019"));
        QCOMPARE(quick->selected_file_entry().path, chosen.path);
    }

    void compact_preview_keeps_selected_match_and_transfer_controls_reachable() {
        QTranslator translator;
        if (qEnvironmentVariableIsSet("FORADECK_TEST_TRANSLATION")) {
            QVERIFY(translator.load(qEnvironmentVariable("FORADECK_TEST_TRANSLATION")));
            qApp->installTranslator(&translator);
        }
        const int scale = qEnvironmentVariableIntValue("FORADECK_TEST_SCALE");
        SearchFixture fixture(scale > 0 ? scale : 200);
        auto &service = *fixture.service;
        QTRY_VERIFY(service.is_ready());
        for (int i = 0; i < 11; ++i) {
            const auto file = fixture.root + "/" + QString(82, 'M') + QString::number(i) + ".txt";
            QVERIFY(write_file(file, QByteArray("Intro ").repeated(80) + " Orchid " + QByteArray::number(i)));
        }
        fixture.configure();
        QTRY_COMPARE_WITH_TIMEOUT(service.files->analysis_progress().ready, 11, 15000);
        auto *overlay = fixture.show_overlay();
        QVERIFY(overlay);
        auto *query = overlay->findChild<QLineEdit *>("overlay_search_input");
        auto *list = overlay->findChild<SearchResults *>();
        auto *notice = overlay->findChild<NotificationBanner *>();
        QVERIFY(query && list && notice);
        list->set_quick_target(file_search_target::documents);
        query->setText("Orchid");
        QTRY_COMPARE(list->result_count(), 11);
        for (int i = 0; i < 10; ++i)
            QTest::keyClick(query, Qt::Key_Down);
        QCOMPARE(list->currentIndex().row(), 10);
        const auto chosen = list->selected_file_entry();
        const auto row_visible = [list] {
            // The delegate leaves a two-pixel gutter. QTreeView can scroll one pixel of it out of view.
            const auto painted = list->visualRect(list->currentIndex()).adjusted(2, 2, -2, -2);
            return painted.isValid() && list->viewport()->rect().contains(painted);
        };
        QTRY_VERIFY(row_visible());
        QTest::keyClick(query, Qt::Key_C, Qt::ControlModifier);
        QTRY_VERIFY(notice->isVisible() && notice->height() > 0);
        QCOMPARE(QApplication::clipboard()->mimeData()->urls(), QList<QUrl>{QUrl::fromLocalFile(chosen.path)});
        QTRY_VERIFY(row_visible());
        QTest::keyClick(query, Qt::Key_F3);
        auto *dialog = overlay->findChild<QDialog *>("file_preview_dialog");
        QVERIFY(dialog);
        auto *area = dialog->findChild<QScrollArea *>("preview_scroll");
        auto *commands = dialog->findChild<QScrollArea *>("preview_commands");
        auto *path = dialog->findChild<QLineEdit *>("preview_path");
        auto *dialog_notice = dialog->findChild<NotificationBanner *>();
        auto *copy = dialog->findChild<QPushButton *>("copy_file");
        auto *excerpt = dialog->findChild<QPushButton *>("copy_excerpt");
        auto *source = dialog->findChild<QPushButton *>("copy_with_source");
        auto *attach = dialog->findChild<QPushButton *>("add_attachment");
        auto *folder = dialog->findChild<QPushButton *>("show_in_folder");
        QVERIFY(area && commands && path && dialog_notice && copy && excerpt && source && attach && folder);
        QVERIFY(path->isReadOnly());
        QCOMPARE(path->text(), QDir::toNativeSeparators(chosen.path));
        const auto button_visible = [commands](QPushButton *button) {
            auto *viewport = commands->viewport();
            return viewport->rect().contains(QRect(button->mapTo(viewport, QPoint()), button->size()));
        };
        folder->setFocus();
        QTRY_VERIFY(folder->hasFocus());
        dialog->resize(dialog->minimumSize());
        QTRY_COMPARE(area->horizontalScrollBar()->maximum(), 0);
        QTRY_VERIFY(commands->verticalScrollBar()->maximum() > 0);
        QTRY_VERIFY(button_visible(folder));
        copy->setFocus();
        QTRY_VERIFY(button_visible(copy));
        QTest::keyClick(copy, Qt::Key_Space);
        QTRY_VERIFY(dialog_notice->isVisible() && dialog_notice->height() > 0);
        QTRY_VERIFY(button_visible(copy));
        QTest::keyClick(copy, Qt::Key_Tab);
        QTRY_VERIFY(excerpt->hasFocus() && button_visible(excerpt));
        QTest::keyClick(excerpt, Qt::Key_Tab);
        QTRY_VERIFY(source->hasFocus() && button_visible(source));
        QTest::keyClick(source, Qt::Key_Space);
        QVERIFY(QApplication::clipboard()->text().contains(path->text()));
        QTest::keyClick(source, Qt::Key_Tab);
        QTRY_VERIFY(attach->hasFocus() && button_visible(attach));
        QTest::keyClick(attach, Qt::Key_Space);
        QCOMPARE(service.attachments->size(), 1);
        QTest::keyClick(attach, Qt::Key_F3);
        QTRY_VERIFY(!overlay->findChild<QDialog *>("file_preview_dialog"));
        QCOMPARE(overlay->focusWidget(), query);
        QCOMPARE(query->text(), QString("Orchid"));
        QCOMPARE(list->selected_file_entry().path, chosen.path);
        QTRY_VERIFY(row_visible());
        notice->dismiss();
        QTRY_VERIFY(!notice->isVisible());
        QVERIFY(!overlay->findChild<QWidget *>("quick_sources")->isVisible());
        QVERIFY(overlay->findChild<QToolButton *>("quick_options")->isVisible());
        QTRY_VERIFY(row_visible());
    }

    void global_empty_state_reports_disabled_search_with_ocr_still_selected() {
        SearchFixture fixture;
        auto &service = *fixture.service;
        QTRY_VERIFY(service.is_ready());
        content_settings disabled{false, {fixture.root}};
        disabled.features.ocr = true;
        service.files->configure(file_search_mode::selected, {fixture.root}, {}, disabled);
        service.set_searching_files(true);
        QTRY_VERIFY(!service.files->indexing_names() && !service.files->sources().isEmpty());
        auto *input = fixture.window->findChild<QLineEdit *>("search_input");
        auto *list = fixture.window->findChild<SearchResults *>("file_list");
        QVERIFY(input && list);
        input->setText("LNK2019");
        QTRY_COMPARE(list->model()->index(0, 0).data().toString(), service.files->content_status());
        QVERIFY(service.files->content_status().contains("Smart search is off"));
        QCOMPARE(input->text(), "LNK2019");
    }

    void explicit_ocr_reports_a_disabled_source_even_with_a_known_tag() {
        SearchFixture fixture;
        auto &service = *fixture.service;
        QTRY_VERIFY(service.is_ready());
        const auto report = fixture.root + "/report.txt";
        QVERIFY(write_file(report, "record"));
        fixture.configure();
        service.files->update_metadata(report, {"work"}, false);
        service.set_file_target(file_search_target::ocr);
        auto *list = fixture.window->findChild<SearchResults *>("file_list");
        auto *input = fixture.window->findChild<QLineEdit *>("search_input");
        auto *overlay = fixture.show_overlay();
        QVERIFY(list && input && overlay);
        auto *quick = overlay->findChild<SearchResults *>();
        auto *query = overlay->findChild<QLineEdit *>("overlay_search_input");
        QVERIFY(quick && query);
        quick->set_quick_target(file_search_target::ocr);
        for (auto *field : {input, query})
            field->setText("LNK2019 #work");
        for (auto *view : {list, quick})
            QTRY_COMPARE(view->model()->index(0, 0).data().toString(), "Text recognition in images is off.");
        for (auto *field : {input, query})
            field->setText("LNK2019 #missing");
        for (auto *view : {list, quick})
            QTRY_COMPARE(view->model()->index(0, 0).data().toString(), "Unknown tags: missing");
    }

    void tag_column_follows_matching_files() {
        SearchFixture fixture;
        QTRY_VERIFY(fixture.service->is_ready());
        const auto report = fixture.root + "/report.txt";
        QVERIFY(write_file(report, "record"));
        fixture.window->resize(1910, 900);
        fixture.configure();
        auto *input = fixture.window->findChild<QLineEdit *>("search_input");
        auto *list = fixture.window->findChild<SearchResults *>("file_list");
        QVERIFY(input && list);
        input->setText("report");
        QTRY_COMPARE(list->result_count(), 1);
        QVERIFY(list->isColumnHidden(1));
        fixture.service->files->update_metadata(report, {"work"}, false);
        QTRY_VERIFY(!list->isColumnHidden(1));
        QCOMPARE(list->model()->index(0, 1).data().toString(), "work");
        fixture.service->files->update_metadata(report, {}, false);
        QTRY_VERIFY(list->isColumnHidden(1));
        QCOMPARE(normalized_path(list->selected_file_entry().path), normalized_path(report));
    }

    void sample_images_stay_out_of_smart_folders_and_text_searches() {
        SearchFixture fixture;
        auto &service = *fixture.service;
        QTRY_VERIFY(service.is_ready());
        service.complete_first_run();
        QTRY_VERIFY(!service.is_first_run() && !service.saving_catalog());
        const auto sample = fixture.root + "/sample.png";
        const auto report = fixture.root + "/report.txt";
        QImage image(32, 32, QImage::Format_RGB32);
        image.fill(Qt::red);
        QVERIFY(image.save(sample));
        QVERIFY(write_file(report, "Report"));
        content_settings options{true, {fixture.root}};
        options.features.photos = true;
        options.features.video = false;
        service.files->configure(file_search_mode::selected, {fixture.root}, {}, options);
        service.set_searching_files(true);
        auto *input = fixture.window->findChild<QLineEdit *>("search_input");
        auto *list = fixture.window->findChild<SearchResults *>("file_list");
        auto *save = fixture.window->findChild<QPushButton *>("save_search");
        QVERIFY(input && list && save);
        auto *toggle = input->findChild<QAction *>("search_by_image");
        QVERIFY(toggle && toggle->isVisible());
        const auto choose = toggle->text();
        const auto save_tip = save->toolTip();
        file_collection rule;
        rule.extensions.insert("txt");
        for (const auto &name : {QStringLiteral("Reports"), QStringLiteral("Text"), QStringLiteral("By name")}) {
            const auto query = name == "Reports" ? QStringLiteral("report") : QString{};
            rule.target = name == "By name" ? file_search_target::names : file_search_target::everywhere;
            service.save_filter({0, name, query, "library", {}, 0, Qt::AscendingOrder, rule});
            QTRY_VERIFY(std::ranges::find(service.catalog().filters, name, &saved_filter::name) !=
                        service.catalog().filters.cend());
            const auto saved = *std::ranges::find(service.catalog().filters, name, &saved_filter::name);
            service.set_file_target(file_search_target::everywhere);
            input->setText("sample");
            QTRY_COMPARE(service.selected_file(), FileManager::saved_path_identity(sample));
            QTRY_VERIFY(save->isEnabled());
            list->find_similar(sample);
            QVERIFY(input->text().isEmpty() && toggle->text() != choose);
            QVERIFY(!save->isEnabled() && save->toolTip() != save_tip);
            save->click();
            QVERIFY(!fixture.window->findChild<QDialog *>("collection_editor"));

            // A format-only rule has no text to change, even when it also changes the source.
            service.apply_filter(saved);
            QCOMPARE(toggle->text(), choose);
            QCOMPARE(input->text(), saved.query);
            QTRY_COMPARE(service.selected_file(), FileManager::saved_path_identity(report));
            QCOMPARE(service.active_collection(), saved.id);
            QCOMPARE(list->result_count(), 1);
            QVERIFY(save->isEnabled());
            QCOMPARE(save->toolTip(), save_tip);
        }

        list->find_similar(sample);
        QCOMPARE(service.active_collection(), 0);
        auto *overlay = fixture.show_overlay();
        QVERIFY(overlay);
        auto *query = overlay->findChild<QLineEdit *>("overlay_search_input");
        auto *open = quick_option(overlay, "open_library");
        auto *quick = overlay->findChild<SearchResults *>();
        QVERIFY(query && open && quick);
        query->setText("report");
        QTRY_COMPARE(normalized_path(quick->selected_file_entry().path), normalized_path(report));
        open->trigger();
        QCOMPARE(input->text(), "report");
        QCOMPARE(toggle->text(), choose);
        QTRY_COMPARE(service.selected_file(), FileManager::saved_path_identity(report));
        list->find_similar(sample);
        toggle->trigger();
        QCOMPARE(input->text(), "report");
        QVERIFY(save->isEnabled());
    }

    void quick_search_samples_the_backdrop_once_before_showing() {
        int samples = 0;
        bool sampled_while_visible = false;
        QWidget *sampled_window = nullptr;
        QRect sampled_area;
        auto environment = fixture_environment();
        environment.search_backdrop = [&](QWidget *window, const QRect &area) {
            ++samples;
            sampled_window = window;
            sampled_area = area;
            sampled_while_visible |= window && window->isVisible();
            QImage grid(16, 8, QImage::Format_ARGB32_Premultiplied);
            grid.fill(samples == 1 ? Qt::red : Qt::blue);
            return grid;
        };
        SearchFixture fixture(100, std::move(environment));
        auto &service = *fixture.service;
        QTRY_VERIFY(service.is_ready());
        service.settings.setValue("appearance/search_glass", true);
        emit service.appearance_changed();
        QCOMPARE(samples, 0);
        auto *overlay = fixture.show_overlay();
        QVERIFY(overlay && sampled_window == overlay && !sampled_area.isEmpty());
        QVERIFY(overlay->rect().contains(sampled_area));
        QCOMPARE(samples, 1);
        QVERIFY(!sampled_while_visible);

        // Render just the panel so the caret, icons and text cannot affect the sampled color.
        const auto panel = [overlay] {
            QImage image(overlay->size() * overlay->devicePixelRatioF(), QImage::Format_ARGB32_Premultiplied);
            image.setDevicePixelRatio(overlay->devicePixelRatioF());
            image.fill(Qt::transparent);
            overlay->render(&image, {}, {}, QWidget::RenderFlags{});
            return image;
        };
        const auto first = panel();
        QCOMPARE(first.pixelColor(0, 0).alpha(), 0);
        QVERIFY(first.pixelColor(9, 9).alpha() < 128);
        // Subtle gradients should retain intermediate levels without producing any temporal noise.
        QCOMPARE(panel(), first);
        const auto check_ramp = [&](int y, int left, int right) {
            int changes = 0;
            for (int x = left + 1; x < right; ++x) {
                const auto a = first.pixelColor(x - 1, y);
                const auto b = first.pixelColor(x, y);
                if (a != b)
                    ++changes;
                QVERIFY(qAbs(a.red() - b.red()) <= 3 && qAbs(a.green() - b.green()) <= 3 &&
                        qAbs(a.blue() - b.blue()) <= 3);
            }
            QVERIFY(changes > (right - left) / 3);
        };
        const auto margin = qRound(28 * first.devicePixelRatio());
        check_ramp(margin, first.width() / 8, first.width() * 3 / 8);
        check_ramp(first.height() - margin - 1, first.width() * 5 / 8, first.width() * 7 / 8);
        auto *query = overlay->findChild<QLineEdit *>("overlay_search_input");
        QVERIFY(query);
        query->setText("1 + 1");
        overlay->resize(overlay->width() - 24, overlay->height());
        QCoreApplication::processEvents();
        query->clear();
        overlay->show_search();
        QCOMPARE(samples, 1);
        QTest::keyClick(query, Qt::Key_Escape);
        QTRY_VERIFY(!overlay->isVisible());
        QCOMPARE(samples, 1);
        const auto hidden = panel();
        QCOMPARE(hidden.pixelColor(hidden.rect().center()), QApplication::palette().color(QPalette::Base));

        QCOMPARE(fixture.show_overlay(), overlay);
        QCOMPARE(samples, 2);
        QVERIFY(!sampled_while_visible);
        const auto second = panel();
        const auto warm = first.pixelColor(first.rect().center());
        const auto cool = second.pixelColor(second.rect().center());
        QVERIFY(warm.red() > cool.red() && warm.blue() < cool.blue());
        overlay->hide();
        service.settings.setValue("appearance/search_glass", false);
        emit service.appearance_changed();
        QCOMPARE(fixture.show_overlay(), overlay);
        const auto opaque = panel();
        QCOMPARE(samples, 2);
        QCOMPARE(opaque.pixelColor(opaque.rect().center()), QApplication::palette().color(QPalette::Base));
        QCOMPARE(opaque.pixelColor(0, 0).alpha(), 0);
    }

    void quick_search_keeps_scope_in_the_options_menu() {
        SearchFixture fixture;
        auto &service = *fixture.service;
        QTRY_VERIFY(service.is_ready());
        fixture.configure();
        service.set_file_target(file_search_target::photos);
        app_record program;
        program.id = 1;
        program.name = "Favorite";
        program.path = QCoreApplication::applicationFilePath();
        program.favorite = program.running = program.available = true;
        service.model.replace({program});
        auto *overlay = fixture.show_overlay();
        QVERIFY(overlay);
        auto *query = overlay->findChild<QLineEdit *>("overlay_search_input");
        auto *quick = overlay->findChild<SearchResults *>();
        auto *sources = overlay->findChild<QWidget *>("quick_sources");
        auto *options = overlay->findChild<QToolButton *>("quick_options");
        auto *scope = quick_option(overlay, "quick_scope");
        QVERIFY(query && quick && sources && options && scope);
        QVERIFY(options->isVisible() && scope->isCheckable() && !scope->isChecked());
        QVERIFY(!sources->isVisible() && quick->mixed_search());
        QVERIFY(query->text().isEmpty());
        QTRY_COMPARE(quick->currentIndex().data().toString(), program.name);
        QVERIFY(quick->currentIndex().data(LibraryModel::running_role).toBool());
        QCOMPARE(quick->currentIndex().data(Qt::AccessibleDescriptionRole), service.model.index(0, 2).data());
        QTest::keyClick(query, Qt::Key_Tab);
        auto *actions = quick->findChild<QMenu *>("quick_actions");
        QVERIFY(actions && actions->isVisible());
        QTest::keyClick(actions, Qt::Key_Escape);
        QVERIFY(overlay->isVisible() && !sources->isVisible());

        auto *menu = options->menu();
        menu->popup(options->mapToGlobal(options->rect().bottomLeft()));
        QTRY_VERIFY(menu->isVisible());
        menu->setActiveAction(scope);
        QTest::keyClick(menu, Qt::Key_Return);
        QTRY_VERIFY(scope->isChecked() && sources->isVisible());
        auto *files = sources->findChild<QPushButton *>("search_files");
        auto *filters = sources->findChild<QPushButton *>("open_file_filters");
        QVERIFY(files && files->isVisible() && filters && filters->isVisible());
        files->click();
        QVERIFY(quick->files_only());
        QCOMPARE(quick->file_target(), file_search_target::everywhere);
        QCOMPARE(service.file_target(), file_search_target::photos);
        quick->set_quick_target(file_search_target::photos);
        overlay->show_search();
        QVERIFY(quick->mixed_search() && !scope->isChecked() && !sources->isVisible());
        QTest::keyClick(query, Qt::Key_Escape);
        QTRY_VERIFY(!overlay->isVisible());
        QCOMPARE(fixture.show_overlay(), overlay);
        QVERIFY(quick->mixed_search() && !sources->isVisible() && !scope->isChecked());
        QCOMPARE(service.file_target(), file_search_target::photos);
    }

    void quick_all_transfers_the_selected_source_to_the_library() {
        SearchFixture fixture;
        auto &service = *fixture.service;
        QTRY_VERIFY(service.is_ready());
        service.complete_first_run();
        QTRY_VERIFY(!service.is_first_run() && !service.saving_catalog());
        const auto report = fixture.root + "/needle.txt";
        QVERIFY(write_file(report, "name only"));
        fixture.configure();
        service.set_file_target(file_search_target::ocr);
        auto *overlay = fixture.show_overlay();
        QVERIFY(overlay);
        auto *query = overlay->findChild<QLineEdit *>("overlay_search_input");
        auto *quick = overlay->findChild<SearchResults *>();
        auto *all = overlay->findChild<QPushButton *>("search_all");
        auto *open = quick_option(overlay, "open_library");
        QVERIFY(query && quick && all && open);
        QVERIFY(all->isChecked() && quick->mixed_search());
        query->setText("needle");
        QTRY_COMPARE(normalized_path(quick->selected_file_entry().path), normalized_path(report));
        QCOMPARE(service.file_target(), file_search_target::ocr);
        open->trigger();
        QVERIFY(service.file_search_active());
        QCOMPARE(service.file_target(), file_search_target::everywhere);
        QTRY_COMPARE(normalized_path(service.selected_file()), normalized_path(report));

        // Transfer before the debounced file search returns, with no selected result yet.
        service.set_file_target(file_search_target::photos);
        QCOMPARE(fixture.show_overlay(), overlay);
        query->setText("needle.txt");
        open->trigger();
        QCOMPARE(service.file_target(), file_search_target::everywhere);
        QTRY_COMPARE(normalized_path(service.selected_file()), normalized_path(report));

        app_record program;
        program.id = 1;
        program.name = "Needle";
        program.path = QCoreApplication::applicationFilePath();
        program.available = true;
        service.model.replace({program});
        QCOMPARE(fixture.show_overlay(), overlay);
        QVERIFY(all->isChecked() && quick->mixed_search());
        query->setText("needle");
        QCOMPARE(quick->currentIndex().data().toString(), program.name);
        open->trigger();
        QVERIFY(!service.searching_files());
    }

    void missing_sample_model_offers_smart_search_settings_data() {
        QTest::addColumn<bool>("saved");
        QTest::newRow("library") << false;
        QTest::newRow("saved-file-details") << true;
    }

    void missing_sample_model_offers_smart_search_settings() {
        QFETCH(bool, saved);
        SearchFixture fixture;
        auto &service = *fixture.service;
        QTRY_VERIFY(service.is_ready());
        const auto path = fixture.root + "/sample.png";
        QImage image(32, 32, QImage::Format_RGB32);
        image.fill(Qt::blue);
        QVERIFY(image.save(path));
        QVERIFY(write_file(fixture.root + "/report.txt", "document"));
        content_settings options{true, {fixture.root}};
        options.features.photos = true;
        options.features.documents = true;
        options.features.ocr = false;
        options.features.video = false;
        service.files->configure(file_search_mode::selected, {fixture.root}, {}, options);
        QVERIFY(!service.files->models()->installed());
        auto *list = fixture.window->findChild<SearchResults *>("file_list");
        auto *setup = fixture.window->findChild<QPushButton *>("setup_empty_search");
        QVERIFY(list && setup);
        if (saved) {
            service.files->set_saved(path, true);
            QTRY_VERIFY(!service.profile_busy());
            service.navigate("files");
            auto *rows = fixture.window->findChild<QTreeWidget *>("my_files_list");
            auto *similar = fixture.window->findChild<QPushButton *>("similar_from_details");
            QVERIFY(rows && similar);
            QTRY_COMPARE(rows->topLevelItemCount(), 1);
            rows->setCurrentItem(rows->topLevelItem(0));
            QTRY_VERIFY(similar->isVisible() && similar->isEnabled());
            const auto selected = service.selected_image();
            QCOMPARE(selected.path, FileManager::saved_path_identity(path));
            QVERIFY(selected.revision);
            QVERIFY(!service.file_search_active());
            similar->click();
            QVERIFY(service.file_search_active());
            QCOMPARE(list->current_sample(), selected);
        } else {
            service.set_searching_files(true);
            list->find_similar(path);
        }
        QVERIFY(list->has_sample());
        QTRY_COMPARE(list->model()->index(0, 0).data().toString(),
                     service.empty_search_hint(file_search_target::photos, {}));
        QTRY_VERIFY(setup->isVisible());
        QCOMPARE(setup->text(), QString("Smart search"));
        setup->click();
        auto *dialog = fixture.window->findChild<QDialog *>("settings");
        QVERIFY(dialog && !fixture.window->findChild<QDialog *>("file_search_setup"));
        auto *category = dialog->findChild<QAbstractButton *>("settings_smart_search_category");
        QVERIFY(category && category->isChecked());
    }

    void quick_search_hands_off_the_selected_image_without_granting_a_folder() {
        SearchFixture fixture;
        auto &service = *fixture.service;
        QTRY_VERIFY(service.is_ready());
        service.complete_first_run();
        QTRY_VERIFY(!service.is_first_run() && !service.saving_catalog());
        const auto report = fixture.root + "/report.txt";
        const auto external = QFileInfo(fixture.root).dir().filePath("sample.bmp");
        QImage image(32, 32, QImage::Format_RGB32);
        image.fill(Qt::blue);
        QVERIFY(image.save(external));
        QVERIFY(write_file(report, "Report"));
        content_settings options{true, {fixture.root}};
        options.features.photos = true;
        options.features.video = false;
        service.files->configure(file_search_mode::selected, {fixture.root}, {}, options);
        QVERIFY(!service.searching_files());
        auto *overlay = fixture.show_overlay();
        QVERIFY(overlay);
        auto *query = overlay->findChild<QLineEdit *>("overlay_search_input");
        auto *quick = overlay->findChild<SearchResults *>();
        auto *open = quick_option(overlay, "open_library");
        QVERIFY(query && quick && open && quick->mixed_search());
        auto *sample = query->findChild<QAction *>("search_by_image");
        QVERIFY(sample);
        QCOMPARE(quick_option(overlay, "search_by_image"), sample);
        QVERIFY(!query->actions().contains(sample));
        query->setText("report");
        quick->find_similar(external, true);
        const auto selected = quick->current_sample();
        QVERIFY(query->actions().contains(sample));
        QVERIFY(selected.external && selected.path == FileManager::saved_path_identity(external));
        QVERIFY(selected.revision && selected.revision == FileManager::file_revision(external));
        QVERIFY(!service.files->analysis_scope().allows(selected.path));
        open->trigger();
        QVERIFY(service.file_search_active());
        auto *input = fixture.window->findChild<QLineEdit *>("search_input");
        auto *list = fixture.window->findChild<SearchResults *>("file_list");
        auto *save = fixture.window->findChild<QPushButton *>("save_search");
        QVERIFY(input && list && save);
        QCOMPARE(list->current_sample(), selected);
        QVERIFY(!query->actions().contains(sample));
        QVERIFY(!quick->has_sample() && input->text().isEmpty() && !save->isEnabled());
        QVERIFY(!service.files->analysis_scope().allows(selected.path));
        auto *toggle = input->findChild<QAction *>("search_by_image");
        QVERIFY(toggle && toggle->isVisible());
        toggle->trigger();
        QCOMPARE(input->text(), "report");
        QTRY_COMPARE(service.selected_file(), FileManager::saved_path_identity(report));

        // Handing off an empty search must also remove an old image in the library.
        list->find_similar(external, true);
        QVERIFY(list->has_sample());
        QCOMPARE(fixture.show_overlay(), overlay);
        QVERIFY(query->text().isEmpty() && !quick->has_sample());
        open->trigger();
        QVERIFY(!list->has_sample() && input->text().isEmpty() && save->isEnabled());
        QTRY_COMPARE(service.selected_file(), FileManager::saved_path_identity(report));

        // A handoff must not silently capture the latest version at the same path.
        QCOMPARE(fixture.show_overlay(), overlay);
        query->setText("report");
        quick->find_similar(external, true);
        QVERIFY(quick->has_sample());
        image.fill(Qt::red);
        QVERIFY(image.save(external));
        QFile replacement(external);
        QVERIFY(replacement.open(QIODevice::ReadWrite));
        QVERIFY(replacement.setFileTime(QDateTime::fromMSecsSinceEpoch(selected.modified),
                                        QFileDevice::FileModificationTime));
        replacement.close();
        QCOMPARE(QFileInfo(external).size(), selected.size);
        QCOMPARE(QFileInfo(external).lastModified().toMSecsSinceEpoch(), selected.modified);
        QVERIFY(FileManager::file_revision(external) != selected.revision);
        QSignalSpy messages(&service, &DesktopService::message);
        open->trigger();
        QVERIFY(!list->has_sample() && !messages.isEmpty());
        QCOMPARE(input->text(), "report");
        QTRY_COMPARE(service.selected_file(), FileManager::saved_path_identity(report));
    }

    void quick_search_does_not_replace_an_open_smart_folder_on_escape() {
        SearchFixture fixture;
        auto &service = *fixture.service;
        QTRY_VERIFY(service.is_ready());
        // Opening the library twice should exercise the switch, without the first-run tour taking focus.
        service.complete_first_run();
        QTRY_VERIFY(!service.is_first_run() && !service.saving_catalog());
        const auto folder = fixture.root + "/chosen";
        const auto outside = fixture.root + "/order-outside.txt";
        const auto excluded = folder + "/order-private.txt";
        QVERIFY(QDir().mkpath(folder));
        for (const auto &path : {folder + "/order-a.txt", folder + "/order-b.txt", excluded, outside}) {
            QVERIFY(write_file(path, "order"));
            service.files->update_metadata(path, {"work"}, true);
        }
        service.files->configure(file_search_mode::selected, {fixture.root});
        file_collection rule;
        rule.target = file_search_target::names;
        rule.folder = normalized_path(folder);
        rule.excluded.insert(normalized_path(excluded));
        service.save_filter({0, "Orders", "order #work", "favorites", {}, 0, Qt::AscendingOrder, rule});
        QTRY_COMPARE(service.catalog().filters.size(), 1);
        const auto saved = service.catalog().filters.first();
        service.apply_filter(saved);
        auto *list = fixture.window->findChild<SearchResults *>("file_list");
        auto *input = fixture.window->findChild<QLineEdit *>("search_input");
        QVERIFY(list && input);
        QTRY_COMPARE(list->result_count(), 2);
        QTRY_VERIFY(!service.files->indexing_names() && list->findChildren<QFutureWatcherBase *>().isEmpty());
        list->setCurrentIndex(list->model()->index(1, 0));
        const auto chosen = service.selected_file();
        QVERIFY(!chosen.isEmpty());
        QSignalSpy changes(&service, &DesktopService::collection_changed);
        QSignalSpy selection(&service, &DesktopService::file_selection_changed);
        auto *overlay = fixture.show_overlay();
        QVERIFY(overlay);
        auto *query = overlay->findChild<QLineEdit *>("overlay_search_input");
        auto *quick = overlay->findChild<SearchResults *>();
        auto *source = overlay->findChild<QComboBox *>("file_search_target");
        auto *applications = overlay->findChild<QPushButton *>("search_applications");
        auto *files = overlay->findChild<QPushButton *>("search_files");
        auto *all = overlay->findChild<QPushButton *>("search_all");
        auto *open = quick_option(overlay, "open_library");
        auto *scope = quick_option(overlay, "quick_scope");
        QVERIFY(query && quick && source && applications && files && all && open && scope);
        QVERIFY(all->isChecked() && quick->mixed_search() && !scope->isChecked());
        QCOMPARE(source->currentData().toString(), "everywhere");
        scope->trigger();
        QVERIFY(applications->isVisible());
        query->setText("order");
        QTRY_COMPARE(quick->result_count(), 4);
        applications->click();
        QCOMPARE(quick->result_count(), 0);
        QVERIFY(applications->isChecked() && !source->isVisible());
        files->click();
        QTRY_COMPARE(quick->result_count(), 4);
        source->setCurrentIndex(source->findData("ocr"));
        QTRY_COMPARE(quick->model()->index(0, 0).data().toString(),
                     service.empty_search_hint(file_search_target::ocr, query->text()));
        QCOMPARE(quick->result_count(), 0);
        source->setCurrentIndex(source->findData("everywhere"));
        QTRY_COMPARE(quick->result_count(), 4);
        all->click();
        QVERIFY(quick->mixed_search());
        QTest::keyClick(query, Qt::Key_Escape);
        QTRY_VERIFY(!overlay->isVisible());
        QTRY_VERIFY(quick->findChildren<QFutureWatcherBase *>().isEmpty());
        QVERIFY(changes.isEmpty() && selection.isEmpty());
        QCOMPARE(service.active_collection(), saved.id);
        QCOMPARE(service.collection_options(), rule);
        QCOMPARE(service.selected_file(), chosen);
        QCOMPARE(service.file_target(), file_search_target::names);
        QCOMPARE(service.section(), "favorites");
        QCOMPARE(input->text(), saved.query);
        QCOMPARE(list->result_count(), 2);

        QCOMPARE(fixture.show_overlay(), overlay);
        QVERIFY(all->isChecked() && query->text().isEmpty() && !scope->isChecked());
        QCOMPARE(source->currentData().toString(), "everywhere");
        query->setText("outside");
        QTRY_COMPARE(quick->result_count(), 1);
        open->trigger();
        QTRY_VERIFY(!overlay->isVisible());
        QCOMPARE(service.active_collection(), 0);
        QCOMPARE(service.section(), "library");
        QCOMPARE(service.file_target(), file_search_target::everywhere);
        QCOMPARE(input->text(), "outside");
        QTRY_COMPARE(normalized_path(service.selected_file()), normalized_path(outside));

        service.apply_filter(saved);
        QTRY_COMPARE(list->result_count(), 2);
        QCOMPARE(fixture.show_overlay(), overlay);
        scope->trigger();
        applications->click();
        query->setText("application");
        open->trigger();
        QTRY_VERIFY(!overlay->isVisible());
        QVERIFY(!service.searching_files() && !service.active_collection());
        QCOMPARE(input->text(), "application");
    }

    void quick_setup_revokes_old_root_without_replacing_the_folder_query() {
        SearchFixture fixture;
        auto &service = *fixture.service;
        QTRY_VERIFY(service.is_ready());
        QTemporaryDir replacement(QDir::current().filePath("new-root-XXXXXX"));
        QVERIFY(replacement.isValid());
        QVERIFY(write_file(fixture.root + "/before.txt", "first"));
        const auto after = replacement.filePath("after.txt");
        QVERIFY(write_file(after, "second"));
        service.setup_file_search(fixture.window.get());
        QPointer<QDialog> initial = fixture.window->findChild<QDialog *>("file_search_setup");
        QVERIFY(initial);
        auto *location = initial->findChild<QLineEdit *>("setup_folder");
        auto *connect = initial->findChild<QPushButton *>("setup_connect");
        QVERIFY(location && connect);
        location->setText(fixture.root);
        connect->click();
        QTRY_VERIFY(!initial);
        file_collection rule;
        rule.folder = normalized_path(fixture.root);
        rule.target = file_search_target::names;
        service.save_filter({0, "Originals", "before", "library", {}, 0, Qt::AscendingOrder, rule});
        QTRY_COMPARE(service.catalog().filters.size(), 1);
        const auto saved = service.catalog().filters.first();
        service.apply_filter(saved);
        auto *input = fixture.window->findChild<QLineEdit *>("search_input");
        auto *list = fixture.window->findChild<SearchResults *>("file_list");
        QVERIFY(input && list);
        QTRY_COMPARE(list->result_count(), 1);
        QTRY_VERIFY(!service.files->indexing_names());
        auto *overlay = fixture.show_overlay();
        QVERIFY(overlay);
        auto *query = overlay->findChild<QLineEdit *>("overlay_search_input");
        auto *quick = overlay->findChild<SearchResults *>();
        auto *source = overlay->findChild<QComboBox *>("file_search_target");
        auto *setup = overlay->findChild<QPushButton *>("setup_empty_search");
        QVERIFY(query && quick && source && setup);
        quick->set_quick_mode(SearchResults::quick_mode::files);
        source->setCurrentIndex(source->findData("ocr"));
        query->setText("after");
        QTRY_VERIFY(setup->isVisible());
        const bool offered = service.can_offer_ocr(file_search_target::ocr);
        QCOMPARE(offered, content_ocr::available());
        if (offered) {
            QTest::mouseClick(setup, Qt::LeftButton);
            QPointer<QDialog> consent = overlay->findChild<QDialog *>("file_search_setup");
            QTRY_VERIFY(consent && consent->isActiveWindow());
            auto *recognize = consent->findChild<QCheckBox *>("setup_ocr");
            auto *enable = consent->findChild<QPushButton *>("setup_connect");
            QVERIFY(recognize && recognize->isChecked() && enable && enable->isEnabled());
            enable->click();
            QTRY_VERIFY(!consent);
            QVERIFY(service.files->content_available() && service.files->analysis_scope().features.ocr);
            QCOMPARE(service.active_collection(), saved.id);
            QCOMPARE(service.file_target(), file_search_target::names);
            QCOMPARE(source->currentData().toString(), "ocr");
            QCOMPARE(query->text(), "after");
            QTRY_COMPARE(list->result_count(), 1);
            QTRY_VERIFY(setup->isVisible());
        }
        QTest::mouseClick(setup, Qt::LeftButton);
        QPointer<QDialog> dialog = overlay->findChild<QDialog *>("file_search_setup");
        QTRY_VERIFY(dialog && dialog->isActiveWindow());
        auto *folder = dialog->findChild<QLineEdit *>("setup_folder");
        auto *ocr = dialog->findChild<QCheckBox *>("setup_ocr");
        auto *replace = dialog->findChild<QCheckBox *>("setup_replace");
        auto *apply = dialog->findChild<QPushButton *>("setup_connect");
        QVERIFY(folder && ocr && replace && apply);
        QCOMPARE(ocr->isChecked(), offered);
        folder->setText(replacement.path());
        QVERIFY(!ocr->isChecked() && !apply->isEnabled());
        replace->click();
        QVERIFY(apply->isEnabled());
        apply->click();
        QTRY_VERIFY(!dialog);
        QVERIFY(overlay->isVisible());
        QCOMPARE(service.active_collection(), saved.id);
        QCOMPARE(service.file_target(), file_search_target::names);
        QCOMPARE(input->text(), saved.query);
        QCOMPARE(source->currentData().toString(), "ocr");
        QCOMPARE(query->text(), "after");
        QVERIFY(!service.files->content_available());
        QTRY_VERIFY(!service.files->indexing_names() && service.selected_file().isEmpty());
        QCOMPARE(list->result_count(), 0);
        source->setCurrentIndex(source->findData("names"));
        QTRY_COMPARE(normalized_path(quick->selected_file_entry().path), normalized_path(after));
        query->setText("before");
        QTRY_COMPARE(quick->result_count(), 0);
        QTest::keyClick(query, Qt::Key_Escape);
        QTRY_VERIFY(!overlay->isVisible());
        QCOMPARE(service.collection_options(), rule);
        QCOMPARE(input->text(), saved.query);
        QCOMPARE(list->result_count(), 0);
    }

    void refreshing_search_keeps_content_match_for_enter_and_copy() {
        class Results final : public SearchResults {
        public:
            using SearchResults::SearchResults;
            QStringList opened;
            bool open_path(const QString &path) override {
                opened.append(path);
                return false; // Avoid changing file usage while delivering the two replies.
            }
        };
        SearchFixture fixture;
        auto &service = *fixture.service;
        QTRY_VERIFY(service.is_ready());
        const auto report = fixture.root + "/report.txt";
        QVERIFY(write_file(report, "needle in text"));
        QVERIFY(write_file(fixture.root + "/needle.txt", "name only"));
        fixture.configure();
        service.set_file_target(file_search_target::everywhere);
        QTRY_COMPARE_WITH_TIMEOUT(service.files->analysis_progress().ready, 2, 15000);
        for (const bool compact : {false, true}) {
            QLineEdit input;
            Results view(service, input, compact, nullptr, !compact);
            input.setText("needle");
            QTRY_COMPARE(view.result_count(), 2);
            QTRY_VERIFY(view.findChildren<QFutureWatcherBase *>().isEmpty());
            for (int row = 0; row < view.model()->rowCount(); ++row) {
                view.setCurrentIndex(view.model()->index(row, 0));
                if (normalized_path(view.selected_file_entry().path) == normalized_path(report))
                    break;
            }
            const auto chosen = view.selected_file_entry();
            QCOMPARE(normalized_path(chosen.path), normalized_path(report));
            QVERIFY(!chosen.excerpt.isEmpty());
            emit service.files->content_index_changed();
            // Deliver the real name result first, even if the content worker finished earlier.
            const auto pending = view.findChildren<QFutureWatcherBase *>();
            QCOMPARE(pending.size(), 2);
            auto *names = dynamic_cast<QFutureWatcher<QVector<file_match>> *>(pending.first());
            QVERIFY(names);
            names->waitForFinished();
            QCOMPARE(names->result().size(), 1);
            QCoreApplication::sendPostedEvents(names, QEvent::FutureCallOut);
            for (const bool complete : {false, true}) {
                if (complete) {
                    pending.last()->waitForFinished();
                    QCoreApplication::sendPostedEvents(pending.last(), QEvent::FutureCallOut);
                }
                QCOMPARE(view.selected_file_entry().path, chosen.path);
                QCOMPARE(view.selected_file_entry().excerpt, chosen.excerpt);
                QApplication::clipboard()->clear();
                QTest::keyClick(&input, Qt::Key_C, Qt::ControlModifier);
                QCOMPARE(QApplication::clipboard()->mimeData()->urls(), QList<QUrl>{QUrl::fromLocalFile(chosen.path)});
                QTest::keyClick(&input, Qt::Key_Return);
                QCOMPARE(view.opened, QStringList{chosen.path});
                view.opened.clear();
            }
        }
    }

    void combined_search_preserves_keyboard_target() {
        SearchFixture fixture;
        auto &service = *fixture.service;
        QTRY_VERIFY(service.is_ready());
        QVERIFY(write_file(fixture.root + "/report.txt", "Lens output"));
        QVERIFY(write_file(fixture.root + "/lens-name.txt", "name only"));
        fixture.configure();
        QTRY_COMPARE_WITH_TIMEOUT(service.files->analysis_progress().ready, 2, 15000);
        app_record record;
        record.id = 1;
        record.name = "Lens";
        record.path = QCoreApplication::applicationFilePath();
        record.available = true;
        record.launch_count = 1;
        record.last_launch = QDateTime::currentSecsSinceEpoch() - 3;
        service.model.replace({record});
        auto *overlay = fixture.show_overlay();
        QVERIFY(overlay);
        auto *quick = overlay->findChild<SearchResults *>();
        auto *query = overlay->findChild<QLineEdit *>("overlay_search_input");
        auto *all = overlay->findChild<QPushButton *>("search_all");
        auto *applications = overlay->findChild<QPushButton *>("search_applications");
        auto *files = overlay->findChild<QPushButton *>("search_files");
        QVERIFY(quick && query && all && applications && files);
        QVERIFY(all->isChecked() && quick->mixed_search());
        query->setText("Lens");
        // The application is selected before the debounce timer or a file worker can run.
        QCOMPARE(quick->currentIndex().data().toString(), record.name);
        QCOMPARE(quick->currentIndex().row(), 0);
        QTRY_COMPARE(quick->result_count(), 3);
        QCOMPARE(quick->currentIndex().data().toString(), record.name);
        QCOMPARE(quick->currentIndex().row(), 0);
        // Moving over a file must neither repaint the full row nor replace the keyboard target.
        auto *viewport = quick->viewport();
        QCoreApplication::processEvents();
        const auto file_index = quick->model()->index(1, 0);
        quick->scrollTo(file_index);
        const auto file_row = quick->visualRect(file_index);
        const QPoint point(file_row.left() + 16, file_row.center().y());
        QVERIFY(viewport->rect().contains(point));
        const auto sample = [&](const QPoint &pos) {
            QHoverEvent move(QEvent::HoverMove, pos, viewport->mapToGlobal(pos), QPoint(-1, -1));
            QCoreApplication::sendEvent(viewport, &move);
            QCoreApplication::sendPostedEvents(nullptr, QEvent::UpdateRequest);
            const auto frame = overlay->grab().toImage();
            return frame.pixelColor(viewport->mapTo(overlay, point) * frame.devicePixelRatio());
        };
        const auto idle = sample(QPoint(-1, -1));
        const auto hovered = sample(point);
        capture(overlay, "quick-search-file-hover.png");
        QVERIFY(hovered != idle);
        QCOMPARE(quick->currentIndex().row(), 0);
        QTest::keyClick(query, Qt::Key_Down);
        const auto selected = sample(point);
        QCOMPARE(sample(QPoint(-1, -1)), selected);
        const auto chosen = quick->selected_file_entry().path;
        QVERIFY(!chosen.isEmpty());
        const auto count = service.files->analysis_progress().ready;
        QVERIFY(write_file(fixture.root + "/lens-extra.txt", "Lens output"));
        QTRY_VERIFY_WITH_TIMEOUT(service.files->analysis_progress().ready > count, 15000);
        QTRY_COMPARE(quick->result_count(), 4);
        QCOMPARE(quick->selected_file_entry().path, chosen);
        QCOMPARE(quick->currentIndex().row(), 1);
        capture(overlay, "search-combined.png");
        applications->click();
        QCOMPARE(quick->result_count(), 1);
        QCOMPARE(quick->currentIndex().data().toString(), record.name);
        files->click();
        QTRY_COMPARE(quick->result_count(), 3);
        QVERIFY(!quick->selected_file_entry().path.isEmpty());
        all->click();
        QTRY_COMPARE(quick->result_count(), 4);
        QCOMPARE(query->text(), record.name);

        // Finish a real search while its queued notifications cannot yet reach the UI.
        // A new edit must invalidate even an answer which is already waiting for delivery.
        QTRY_VERIFY(quick->findChildren<QFutureWatcherBase *>().isEmpty());
        quick->set_search_active(false);
        query->setText("extra");
        quick->set_search_active(true);
        const auto pending = quick->findChildren<QFutureWatcherBase *>();
        QVERIFY(!pending.isEmpty());
        for (auto *watcher : pending)
            watcher->waitForFinished();
        bool stale = false;
        QObject observer;
        connect(quick, &SearchResults::height_changed, &observer, [&] {
            for (int row = 0; row < quick->model()->rowCount(); ++row)
                stale |= quick->model()->index(row, 0).data().toString() == "lens-extra.txt";
        });
        query->setText("report");
        QTRY_COMPARE(normalized_path(quick->selected_file_entry().path), normalized_path(fixture.root + "/report.txt"));
        QTRY_VERIFY(quick->findChildren<QFutureWatcherBase *>().isEmpty());
        QVERIFY(!stale);

        // A file block must not discard the application matches beyond the two immediate launches.
        QVector<app_record> programs;
        for (int id = 1; id <= 3; ++id) {
            record.id = id;
            record.name = QString("Lens %1").arg(id);
            programs.append(record);
        }
        service.model.replace(programs);
        query->setText("Lens");
        QTRY_COMPARE(quick->result_count(), 6);
        QCOMPARE(quick->model()->index(0, 0).data().toString(), programs[0].name);
        QCOMPARE(quick->model()->index(1, 0).data().toString(), programs[1].name);
        for (int row = 2; row < 5; ++row)
            QVERIFY(quick->model()->index(row, 0).data().toString().endsWith(".txt"));
        for (int i = 0; i < 5; ++i)
            QTest::keyClick(query, Qt::Key_Down);
        QCOMPARE(quick->currentIndex().data().toString(), programs[2].name);
    }

    void combined_search_offers_launch_before_file_work() {
        SearchFixture fixture;
        auto &service = *fixture.service;
        QTRY_VERIFY(service.is_ready());
        QVERIFY(write_file(fixture.root + "/Camera-Lens.txt", "Camera Lens"));
        fixture.configure();
        QTRY_COMPARE_WITH_TIMEOUT(service.files->analysis_progress().ready, 1, 15000);
        QVector<app_record> apps;
        for (int id = 1; id <= 512; ++id) {
            app_record record;
            record.id = id;
            record.name = id == 1 ? "Lens" : id == 2 ? "Camera" : QString("Tool %1").arg(id);
            record.path = QCoreApplication::applicationFilePath();
            record.available = true;
            apps.append(record);
        }
        service.model.replace(apps);
        auto *overlay = fixture.show_overlay();
        QVERIFY(overlay);
        auto *quick = overlay->findChild<SearchResults *>();
        auto *query = overlay->findChild<QLineEdit *>("overlay_search_input");
        auto *all = overlay->findChild<QPushButton *>("search_all");
        auto *applications = overlay->findChild<QPushButton *>("search_applications");
        QVERIFY(quick && query && all && applications);
        QVector<qint64> mixed;
        QVector<qint64> separate;
        const int rounds = qEnvironmentVariableIntValue("FORADECK_TEST_SEARCH_TIMING") == 1 ? 80 : 8;
        for (const bool combined : {false, true, true, false}) {
            (combined ? all : applications)->click();
            query->setText("Camera");
            QTRY_COMPARE(quick->result_count(), combined ? 2 : 1);
            for (int index = 0; index < rounds; ++index) {
                const auto &name = apps.at(index % 2).name;
                QElapsedTimer timer;
                timer.start();
                query->setText(name);
                const auto selected = quick->currentIndex();
                (combined ? mixed : separate).append(timer.nsecsElapsed());
                // No event processing, delay, or file response is needed before Enter can act.
                QCOMPARE(selected.row(), 0);
                QCOMPARE(selected.data().toString(), name);
            }
        }
        for (auto *samples : {&separate, &mixed}) {
            std::ranges::sort(*samples);
            qInfo() << (samples == &mixed ? "All" : "Applications") << "512 apps, query to selection in microseconds"
                    << "samples" << samples->size() << "p50" << samples->at(samples->size() / 2) / 1000 << "p95"
                    << samples->at(samples->size() * 95 / 100) / 1000;
        }
    }

    void running_steam_action_requests_activation_only() {
        std::atomic_int activations{0};
        std::atomic_int launches{0};
        auto environment = fixture_environment();
        environment.launcher = [&](const app_record &record, Application::launch_mode mode) -> qint64 {
            if (mode == Application::launch_mode::activate_only && record.target_kind == "steam" && record.path == "42")
                ++activations;
            else
                ++launches;
            return 0;
        };
        SearchFixture fixture(100, std::move(environment));
        auto &service = *fixture.service;
        QTRY_VERIFY(service.is_ready());
        app_record program;
        program.name = "FixtureGame";
        program.target_kind = "steam";
        program.path = "42";
        QVERIFY(service.save_application(program));
        QTRY_COMPARE(service.catalog().applications.size(), 1);
        auto *overlay = fixture.show_overlay();
        QVERIFY(overlay);
        auto *quick = overlay->findChild<SearchResults *>();
        auto *query = overlay->findChild<QLineEdit *>("overlay_search_input");
        QVERIFY(quick && query);
        // Simulate the monitored process independently of installed games or a running Steam client.
        auto running = service.catalog().applications.first();
        running.executable_path = fixture.root + "/game.exe";
        running.running = running.available = true;
        service.model.replace({running});
        query->setText(running.name);
        QCOMPARE(quick->result_count(), 1);
        quick->show_actions();
        auto *menu = quick->findChild<QMenu *>("quick_actions");
        QVERIFY(menu);
        QAction *activate = nullptr;
        for (auto *action : menu->actions())
            if (action->text() == QCoreApplication::translate("Fora.Deck", "Switch to running window"))
                activate = action;
        QCOMPARE(activate != nullptr, desktop_platform::window_activation_supported());
        if (activate) {
            QSignalSpy finished(&service, &DesktopService::application_launch_finished);
            activate->trigger();
            QTRY_COMPARE(finished.size(), 1);
            QCOMPARE(activations.load(), 1);
            QCOMPARE(service.catalog().applications.first().launch_count, running.launch_count);
        }
        QCOMPARE(launches.load(), 0);
    }

    void enter_launches_immediately_in_both_modes() {
        std::atomic_int launches{0};
        std::atomic<qint64> launched_id{0};
        auto environment = fixture_environment();
        environment.launcher = [&](const app_record &record, Application::launch_mode mode) -> qint64 {
            if (mode != Application::launch_mode::launch || record.name != "QuickLens")
                throw std::runtime_error("Unexpected launch parameters");
            launched_id = record.id;
            ++launches;
            return 0;
        };
        SearchFixture fixture(100, std::move(environment));
        auto &service = *fixture.service;
        QTRY_VERIFY(service.is_ready());
        service.settings.setValue("behavior/relaunch", "launch");
        app_record program;
        program.name = "QuickLens";
        program.path = QCoreApplication::applicationFilePath();
        QVERIFY(service.save_application(program));
        QTRY_COMPARE(service.catalog().applications.size(), 1);
        const auto id = service.catalog().applications.first().id;
        QVERIFY(write_file(fixture.root + "/QuickLens.txt", "QuickLens"));
        fixture.configure();
        QTRY_COMPARE_WITH_TIMEOUT(service.files->analysis_progress().ready, 1, 15000);
        int expected = 0;
        for (const bool combined : {false, true}) {
            auto *overlay = fixture.show_overlay();
            QVERIFY(overlay);
            auto *quick = overlay->findChild<SearchResults *>();
            auto *query = overlay->findChild<QLineEdit *>("overlay_search_input");
            auto *mode = overlay->findChild<QPushButton *>(combined ? "search_all" : "search_applications");
            QVERIFY(quick && query && mode);
            mode->click();
            query->clear();
            QElapsedTimer timer;
            qint64 requested = -1;
            qint64 completed = -1;
            QObject observer;
            connect(&service, &DesktopService::operation_changed, &observer, [&](const operation_result &result) {
                if (result.operation == "launch" && result.state == operation_state::loading)
                    requested = timer.nsecsElapsed();
            });
            connect(&service, &DesktopService::application_launch_finished, &observer,
                    [&](qint64 target, const operation_result &result) {
                        if (target == id && result.state == operation_state::completed)
                            completed = timer.nsecsElapsed();
                    });
            timer.start();
            query->setText(program.name);
            QCOMPARE(quick->currentIndex().data().toString(), program.name);
            QTest::keyClick(query, Qt::Key_Return);
            QVERIFY(requested >= 0);
            QTRY_VERIFY(completed >= requested);
            ++expected;
            QCOMPARE(launches.load(), expected);
            QCOMPARE(launched_id.load(), id);
            QTRY_COMPARE(service.model.find(id)->launch_count, expected);
            QTRY_VERIFY(!overlay->isVisible());
            qInfo() << (combined ? "All" : "Applications") << "query through Enter, microseconds to launch request"
                    << requested / 1000 << "to completion" << completed / 1000;
        }
    }

    void media_actions_follow_the_selected_moment() {
        file_match match;
        match.moment_ms = 67000;
        match.moments = {5000, 67000};
        const auto best = search_results::file_entry(match, true);
        QCOMPARE(best.first_moment(), match.moment_ms);
        QCOMPARE(best.moments, (QVector<qint64>{67000, 5000}));
        match.speech_ms = 5000;
        QCOMPARE(search_results::file_entry(match).first_moment(), match.speech_ms);

        SearchFixture fixture;
        auto &service = *fixture.service;
        QTRY_VERIFY(service.is_ready());
        const auto path = fixture.root + "/video.mp4";
        QVERIFY(write_file(path, "Invalid local video"));
        SearchPreview preview(
            service, false, fixture.window.get(), nullptr,
            [](const QString &, qint64, const content_index::cancellation &) { return QImage{}; }, [] { return true; });
        search_entry entry{search_entry::kind::file, "video.mp4", path};
        const QFileInfo metadata(path);
        entry.modified = metadata.lastModified().toMSecsSinceEpoch();
        entry.size = metadata.size();
        entry.extension = "mp4";
        entry.moments = {5000, 67000};
        preview.set_entry(entry);
        auto *moments = preview.findChild<QComboBox *>("match_moment");
        auto *play = preview.findChild<QPushButton *>("play_at");
        auto *copy = preview.findChild<QPushButton *>("copy_time");
        QVERIFY(moments && play && copy);
        QCOMPARE(moments->count(), 2);
        QVERIFY(play->isVisible());
        QCOMPARE(play->text(), QString("Play from 00:05"));
        copy->click();
        QCOMPARE(QApplication::clipboard()->text(), QString("00:00:05"));
        moments->setCurrentIndex(1);
        copy->click();
        QCOMPARE(QApplication::clipboard()->text(), QString("00:01:07"));
        QCOMPARE(play->text(), QString("Play from 01:07"));
        entry.favorite = true;
        entry.tags = {"work"};
        preview.set_entry(entry);
        QCOMPARE(moments->currentIndex(), 1);
    }

    void matched_frame_changes_with_moment() {
        SearchFixture fixture;
        auto &service = *fixture.service;
        QTRY_VERIFY(service.is_ready());
        const auto path = fixture.root + "/two scenes #1.mkv";
        QVERIFY(write_file(path, "two synthetic frames"));
        QVERIFY(content_video::preview_frame(path, 200, [] { return true; }).isNull());
        QVERIFY(content_video::preview_frame(path, -1, [] { return false; }).isNull());
        QVERIFY(content_video::preview_frame("https://invalid.invalid/path.mkv", 0, [] { return false; }).isNull());
        const auto frame = [path](const QString &file, qint64 moment, const content_index::cancellation &cancelled) {
            if (file != path || cancelled() || (moment != 200 && moment != 1500))
                return QImage{};
            QImage pixels(160, 90, QImage::Format_RGB32);
            pixels.fill(moment == 200 ? Qt::red : Qt::blue);
            return pixels;
        };
        SearchPreview preview(service, false, fixture.window.get(), nullptr, frame, [] { return false; });
        search_entry entry{search_entry::kind::file, "two scenes #1.mkv", path};
        const QFileInfo metadata(path);
        entry.modified = metadata.lastModified().toMSecsSinceEpoch();
        entry.size = metadata.size();
        entry.extension = "mkv";
        entry.moments = {200, 1500};
        preview.resize(400, 450);
        preview.set_entry(entry);
        auto *moments = preview.findChild<QComboBox *>("match_moment");
        auto *image = preview.findChild<QWidget *>("preview_image");
        QVERIFY(moments && image);
        const auto pixel = [image] {
            const auto bitmap = image->grab().toImage();
            return bitmap.pixelColor(bitmap.rect().center());
        };
        QTRY_VERIFY_WITH_TIMEOUT(image->isVisible() && pixel().red() > 235, 10000);
        QVERIFY(pixel().blue() < 15);
        moments->setCurrentIndex(1);
        QVERIFY(!image->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(image->isVisible() && pixel().blue() > 235, 10000);
        QVERIFY(pixel().red() < 15);
        capture(&preview, "search-video.png");
        moments->setCurrentIndex(0);
        preview.set_entry({});
        QVERIFY(!preview.isVisible());
    }

    void pdf_navigation_uses_the_indexed_page_and_current_source() {
        if (!content_documents::supported("pdf"))
            QSKIP("PDF preview requires a build with PDFium.");
        SearchFixture fixture;
        auto &service = *fixture.service;
        QTRY_VERIFY(service.is_ready());
        const auto path = fixture.root + "/numbered.pdf";
        QVERIFY(write_file(path, search_test_pdf()));
        fixture.configure();
        QTRY_COMPARE_WITH_TIMEOUT(service.files->analysis_progress().ready, 1, 15000);
        auto *input = fixture.window->findChild<QLineEdit *>("search_input");
        auto *list = fixture.window->findChild<SearchResults *>("file_list");
        QVERIFY(input && list);
        input->setText("orchard");
        QTRY_COMPARE(list->result_count(), 1);
        const auto entry = list->selected_file_entry();
        QCOMPARE(entry.text_position, 2);
        QCOMPARE(entry.phrase, input->text());
        QVERIFY(!entry.context.contains("Green"));
        auto *panel = fixture.window->findChild<QWidget *>("file_details");
        QVERIFY(panel);
        auto *position = panel->findChild<QLabel *>("pdf_position");
        auto *image = panel->findChild<QWidget *>("preview_image");
        auto *quote = panel->findChild<QPlainTextEdit *>("match_context");
        auto *source = panel->findChild<QPushButton *>("copy_with_source");
        auto *next = panel->findChild<QPushButton *>("next_match");
        auto *previous = panel->findChild<QPushButton *>("previous_match");
        auto *zoom = panel->findChild<QPushButton *>("zoom_match");
        QVERIFY(position && image && quote && source && next && previous && zoom);
        QTRY_COMPARE_WITH_TIMEOUT(position->text(), QString("Page 2 · 1 / 3"), 10000);
        QVERIFY(image->isVisible());
        QVERIFY(zoom->isVisible());
        QVERIFY(!previous->isEnabled());
        QVERIFY(next->isEnabled());
        QVERIFY(quote->toPlainText().contains("Red"));
        capture(fixture.window.get(), "search-pdf-library.png");
        next->click();
        QTRY_VERIFY(quote->toPlainText().contains("Green"));
        QCOMPARE(position->text(), QString("Page 3 · 2 / 3"));
        QCOMPARE(quote->extraSelections().size(), 2);
        list->toggle_favorite();
        QTRY_VERIFY(list->selected_file_entry().favorite);
        QCOMPARE(position->text(), QString("Page 3 · 2 / 3"));
        QVERIFY(quote->toPlainText().contains("Green"));
        source->click();
        QVERIFY(QApplication::clipboard()->text().endsWith(" · Page 3"));
        next->click();
        QTRY_VERIFY(source->isEnabled());
        QCOMPARE(position->text(), QString("Page 3 · 3 / 3"));
        QVERIFY(!next->isEnabled());
        QVERIFY(previous->isEnabled());
        previous->click();
        previous->click();
        QTRY_VERIFY(quote->toPlainText().contains("Red"));
        QCOMPARE(position->text(), QString("Page 2 · 1 / 3"));
        // A narrow library folds the side panel. The same match remains available through F3.
        fixture.window->resize(920, 680);
        QTRY_VERIFY(!panel->isVisible());
        QTest::keyClick(input, Qt::Key_F3);
        auto *dialog = fixture.window->findChild<QDialog *>("file_preview_dialog");
        QVERIFY(dialog);
        auto *dialog_image = dialog->findChild<QWidget *>("preview_image");
        QTRY_VERIFY(dialog_image && dialog_image->isVisible());
        auto *area = dialog->findChild<QScrollArea *>("preview_scroll");
        auto *copy = dialog->findChild<QPushButton *>("copy_file");
        QVERIFY(area && copy && copy->isVisible());
        const auto button = copy->mapTo(dialog, copy->rect().center());
        QVERIFY(dialog->rect().contains(button));
        area->verticalScrollBar()->setValue(area->verticalScrollBar()->maximum());
        QCOMPARE(copy->mapTo(dialog, copy->rect().center()), button);
        area->verticalScrollBar()->setValue(0);
        capture(dialog, "search-pdf-dialog.png");
        dialog->reject();
        input->setText("Lemon orchard");
        QTRY_COMPARE(list->selected_file_entry().text_position, 3);
        QTRY_COMPARE(position->text(), QString("Page 3 · 1 / 1"));
        QCOMPARE(quote->extraSelections().size(), 1);
        QCOMPARE(quote->extraSelections().first().cursor.selectedText(), QString("Lemon orchard"));
        input->setText("red lemon");
        QTRY_COMPARE(position->text(), QString("Page 2 · 1 / 2"));
        next->click();
        QTRY_COMPARE(position->text(), QString("Page 3 · 2 / 2"));
        QTRY_COMPARE(quote->extraSelections().size(), 1);
        QCOMPARE(quote->extraSelections().first().cursor.selectedText(), QString("Lemon"));
        input->setText("\"Green orchard\"");
        QTRY_COMPARE(position->text(), QString("Page 3 · 1 / 1"));
        QCOMPARE(quote->extraSelections().size(), 1);
        QVERIFY(quote->extraSelections().first().cursor.selectedText().contains("Green"));
        input->setText("\"orchard Green\"");
        QTRY_COMPARE(list->selected_file_entry().text_position, 2);
        QTRY_COMPARE(position->text(), QString("Page 2 · 1 / 2"));
        QCOMPARE(quote->extraSelections().size(), 1);
        QCOMPARE(quote->extraSelections().first().cursor.selectedText(), QString("orchard"));
        next->click();
        QTRY_COMPARE(position->text(), QString("Page 3 · 2 / 2"));
        QTRY_VERIFY(source->isEnabled());
        QCOMPARE(quote->extraSelections().size(), 1);
        QCOMPARE(quote->extraSelections().first().cursor.selectedText(), QString("Green"));
    }

    void document_excerpt_revalidates_its_scope_and_file() {
        SearchFixture fixture;
        auto &service = *fixture.service;
        QTRY_VERIFY(service.is_ready());
        const auto path = fixture.root + "/page.txt";
        QVERIFY(write_file(path, "Report 2020\nReport 2021"));
        fixture.configure();
        QTRY_COMPARE_WITH_TIMEOUT(service.files->analysis_progress().ready, 1, 15000);
        auto scope = service.files->analysis_scope();
        const auto matches =
            content_index::find(scope, {}, 0, 5, [](file_match &) { return true; }, [] { return false; }, "Report");
        QCOMPARE(matches.size(), 1);
        auto match = matches.constFirst();
        QCOMPARE(content_index::document_text(scope, match, 11), QString("Report 2020"));
        QCOMPARE(content_index::document_text(scope, match), QString("Report 2020\nReport 2021"));
        scope.features.documents = false;
        QVERIFY(content_index::document_text(scope, match).isEmpty());
        scope.features.documents = true;
        const auto volume = match.volume_device;
        match.volume_device = "replaced";
        QVERIFY(content_index::document_text(scope, match).isEmpty());
        match.volume_device = volume;
        const auto result = search_results::file_entry(match);
        const std::unique_ptr<QMimeData> transfer(search_preview::file_data(service, result));
        QVERIFY(transfer && transfer->urls().size() == 1);
        service.files->configure(file_search_mode::off);
        QVERIFY(transfer->urls().isEmpty());
        QVERIFY(transfer->text().isEmpty());
        QVERIFY(QFileInfo::exists(path));
        QVERIFY(write_file(path, "changed"));
        QVERIFY(content_index::document_text(scope, match).isEmpty());
    }

    void recent_items_respect_hiding_and_clearing() {
        SearchFixture fixture;
        auto &service = *fixture.service;
        QTRY_VERIFY(service.is_ready());
        const auto hidden = fixture.root + "/private";
        QVERIFY(QDir().mkpath(hidden));
        QVERIFY(write_file(fixture.root + "/visible.txt", "visible"));
        QVERIFY(write_file(hidden + "/private.txt", "hidden"));
        fixture.configure();
        QTRY_COMPARE_WITH_TIMEOUT(service.files->analysis_progress().ready, 2, 15000);
        app_record record;
        record.id = 1;
        record.name = "Recently used";
        record.path = QCoreApplication::applicationFilePath();
        record.available = true;
        record.launch_count = 1;
        record.last_launch = QDateTime::currentSecsSinceEpoch() - 3;
        service.model.replace({record});
        auto *overlay = fixture.show_overlay();
        QVERIFY(overlay);
        auto *quick = overlay->findChild<SearchResults *>();
        auto *query = overlay->findChild<QLineEdit *>("overlay_search_input");
        auto *clear = quick_option(overlay, "clear_recent");
        QVERIFY(quick && query && clear);
        QVERIFY(query->text().isEmpty());
        QTRY_COMPARE(quick->result_count(), 3);
        QCOMPARE(quick->model()->index(0, 0).data().toString(), record.name);
        service.settings.setValue("files/hidden_recent", QStringList{hidden});
        service.files->set_recent_filter({hidden}, 0);
        QTRY_COMPARE(quick->result_count(), 2);
        QCOMPARE(quick->model()->index(1, 0).data().toString(), QString("visible.txt"));
        query->setText("private.txt");
        QTRY_COMPARE(quick->model()->index(0, 0).data().toString(), QString("private.txt"));
        query->clear();
        for (int row = 0; row < quick->model()->rowCount(); ++row)
            QVERIFY(quick->model()->index(row, 0).data().toString() != "private.txt");
        QTRY_COMPARE(quick->result_count(), 2);
        QVERIFY(clear->isVisible());
        clear->trigger();
        QTRY_COMPARE(quick->result_count(), 0);
        QVERIFY(service.recent_cutoff() > 0);
        QVERIFY(write_file(fixture.root + "/newer.txt", "new addition"));
        QTRY_COMPARE_WITH_TIMEOUT(quick->result_count(), 1, 15000);
        QCOMPARE(quick->currentIndex().data().toString(), QString("newer.txt"));

        // Clearing history must not suppress pinned items. Hidden folders remain excluded.
        service.files->update_metadata(fixture.root + "/visible.txt", {}, true);
        service.files->update_metadata(hidden + "/private.txt", {}, true);
        record.favorite = true;
        record.launch_count = 0;
        record.last_launch = 0;
        service.model.replace({record});
        overlay->hide();
        QCOMPARE(fixture.show_overlay(), overlay);
        QTRY_COMPARE(quick->result_count(), 3);
        QCOMPARE(quick->model()->index(0, 0).data().toString(), record.name);
        QCOMPARE(quick->model()->index(1, 0).data().toString(), QString("visible.txt"));
        QCOMPARE(quick->model()->index(2, 0).data().toString(), QString("newer.txt"));
        clear->trigger();
        QTRY_COMPARE(quick->result_count(), 2);
        QCOMPARE(quick->model()->index(0, 0).data().toString(), record.name);
        QCOMPARE(quick->model()->index(1, 0).data().toString(), QString("visible.txt"));
    }

    void disconnecting_a_name_only_result_withdraws_pending_file_transfers() {
        SearchFixture fixture;
        auto &service = *fixture.service;
        QTRY_VERIFY(service.is_ready());
        const auto path = fixture.root + "/report.txt";
        QVERIFY(write_file(path, "unchanged"));
        service.files->configure(file_search_mode::selected, {fixture.root}, {}, {false});
        service.set_searching_files(true);
        auto *input = fixture.window->findChild<QLineEdit *>("search_input");
        auto *list = fixture.window->findChild<SearchResults *>("file_list");
        QVERIFY(input && list);
        input->setText("report.txt");
        QTRY_COMPARE(list->result_count(), 1);
        const auto row = list->selected_file_entry();
        QVERIFY(row.match_detail.isEmpty() && !row.saved);
        const std::unique_ptr<QMimeData> transfer(list->model()->mimeData({list->currentIndex()}));
        QVERIFY(transfer && transfer->urls().size() == 1);
        service.files->configure(file_search_mode::selected, {fixture.root}, {fixture.root}, {false});
        QVERIFY(transfer->urls().isEmpty());
        QVERIFY(transfer->text().isEmpty());
        service.files->configure(file_search_mode::selected, {fixture.root}, {}, {false});
        QTRY_COMPARE(list->result_count(), 1);
        QVERIFY(transfer->urls().isEmpty());
        const std::unique_ptr<QMimeData> fresh(search_preview::file_data(service, list->selected_file_entry()));
        QVERIFY(fresh && fresh->urls().size() == 1);
        service.files->configure(file_search_mode::off);
        QVERIFY(fresh->urls().isEmpty());
        QVERIFY(QFileInfo::exists(path));
    }

    void image_copy_keeps_the_latest_request_and_respects_revocation() {
        SearchFixture fixture;
        auto &service = *fixture.service;
        QTRY_VERIFY(service.is_ready());
        QImage screenshot(430, 85, QImage::Format_RGB32);
        screenshot.fill(Qt::red);
        QVERIFY(screenshot.save(fixture.root + "/first.png"));
        screenshot.fill(Qt::blue);
        QVERIFY(screenshot.save(fixture.root + "/second.png"));
        fixture.configure();
        auto *input = fixture.window->findChild<QLineEdit *>("search_input");
        auto *list = fixture.window->findChild<SearchResults *>("file_list");
        QVERIFY(input && list);
        input->setText("first.png");
        QTRY_VERIFY(list->selected_file_entry().path.endsWith("first.png"));
        const auto first = list->selected_file_entry();
        input->setText("second.png");
        QTRY_VERIFY(list->selected_file_entry().path.endsWith("second.png"));
        const auto second = list->selected_file_entry();
        auto *clipboard = QApplication::clipboard();
        const auto pending = [&] {
            return service.findChildren<QFutureWatcherBase *>(QString{}, Qt::FindDirectChildrenOnly);
        };
        QTRY_VERIFY(pending().isEmpty());
        clipboard->setText("before");
        search_preview::copy_image(service, first);
        // The first decode finishes, but the GUI has not handled its result yet.
        QCOMPARE(pending().size(), 1);
        pending().first()->waitForFinished();
        search_preview::copy_image(service, second);
        QCOMPARE(pending().size(), 2);
        QTRY_VERIFY(pending().isEmpty());
        QCOMPARE(clipboard->image().size(), screenshot.size());
        QCOMPARE(clipboard->image().pixelColor(30, 30), QColor(Qt::blue));

        struct decode_state {
            std::atomic_int reads{0};
            std::atomic_int cancelled{0};
            QSemaphore entered;
            QSemaphore resume;
        };
        for (const bool revoke : {false, true}) {
            const auto state = std::make_shared<decode_state>();
            const auto release = qScopeGuard([state] { state->resume.release(); });
            const auto decode = [state, path = second.path](const QString &file,
                                                            const content_index::cancellation &cancelled) {
                if (++state->reads == 1) {
                    state->entered.release();
                    if (!state->resume.tryAcquire(1, 10000))
                        return QImage{};
                }
                if (cancelled()) {
                    ++state->cancelled;
                    return QImage{};
                }
                QImage result(8, 8, QImage::Format_RGB32);
                result.fill(file == path ? Qt::blue : Qt::red);
                return result;
            };
            clipboard->setText("before");
            search_preview::copy_image(service, first, false, decode);
            QVERIFY(state->entered.tryAcquire(1, 5000));
            for (int i = 0; i < 10; ++i)
                search_preview::copy_image(service, first, false, decode);
            search_preview::copy_image(service, second, false, decode);
            QCOMPARE(state->reads.load(), 1);
            if (revoke)
                service.files->configure(file_search_mode::off);
            state->resume.release();
            QTRY_COMPARE(state->cancelled.load(), 1);
            QTRY_VERIFY(pending().isEmpty());
            QCOMPARE(state->reads.load(), revoke ? 1 : 2);
            if (revoke) {
                QCOMPARE(clipboard->text(), QString("before"));
                fixture.configure();
            } else {
                QCOMPARE(clipboard->image().size(), QSize(8, 8));
                QCOMPARE(clipboard->image().pixelColor(0, 0), QColor(Qt::blue));
            }
        }
        search_preview::copy_image(service, first);
        clipboard->setText("newer action");
        QTRY_VERIFY(pending().isEmpty());
        QCOMPARE(clipboard->text(), QString("newer action"));
        search_preview::copy_image(service, first);
        service.files->configure(file_search_mode::off);
        QTRY_VERIFY(pending().isEmpty());
        QCOMPARE(clipboard->text(), QString("newer action"));
    }

    void clipboard_and_drag_keep_originals() {
        SearchFixture fixture;
        QTRY_VERIFY(fixture.service->is_ready());
        const auto path = fixture.root + "/selection #1.png";
        QImage screenshot(430, 85, QImage::Format_RGB32);
        screenshot.fill(Qt::red);
        QVERIFY(screenshot.save(path));
        fixture.configure();
        auto *input = fixture.window->findChild<QLineEdit *>("search_input");
        auto *list = fixture.window->findChild<SearchResults *>("file_list");
        auto *cards = fixture.window->findChild<QListView *>("file_cards");
        QVERIFY(input && list && cards);
        input->setText("selection");
        QTRY_COMPARE(list->result_count(), 1);
        QVERIFY(cards->dragEnabled());
        auto *overlay = fixture.show_overlay();
        QVERIFY(overlay);
        auto *quick = overlay->findChild<SearchResults *>();
        auto *query = overlay->findChild<QLineEdit *>("overlay_search_input");
        QVERIFY(quick && query);
        query->setText("selection");
        QTRY_COMPARE(quick->result_count(), 1);
        for (auto *results : {list, quick}) {
            const auto current = results->currentIndex();
            QVERIFY(current.flags() & Qt::ItemIsDragEnabled);
            QVERIFY(results->dragEnabled());
            QCOMPARE(results->model()->supportedDragActions(), Qt::CopyAction);
            const std::unique_ptr<QMimeData> data(results->model()->mimeData({current}));
            QVERIFY(data);
            QCOMPARE(data->urls().size(), 1);
            QCOMPARE(normalized_path(data->urls().first().toLocalFile()),
                     normalized_path(results->selected_file_entry().path));
        }
        auto *clipboard = QApplication::clipboard();
        query->setSelection(0, 6);
        QTest::keyClick(query, Qt::Key_C, Qt::ControlModifier);
        QCOMPARE(clipboard->text(), QString("select"));
        query->deselect();
        QTest::keyClick(query, Qt::Key_C, Qt::ControlModifier);
        QVERIFY(clipboard->mimeData()->hasUrls());
        QVERIFY(!clipboard->mimeData()->hasImage());
        const auto selected = quick->selected_file_entry();
        QCOMPARE(normalized_path(clipboard->mimeData()->urls().constFirst().toLocalFile()),
                 normalized_path(selected.path));
        quick->show_actions();
        auto *menu = quick->findChild<QMenu *>("file_result_actions");
        QVERIFY(menu);
        QTRY_VERIFY(menu->windowHandle() && menu->windowHandle()->isExposed());
        auto *pixels = menu->findChild<QAction *>("copy_image");
        QVERIFY(pixels);
        menu->setActiveAction(pixels);
        QTest::keyClick(menu, Qt::Key_Return);
        QTRY_COMPARE(clipboard->image().size(), screenshot.size());
        QCOMPARE(clipboard->image().pixelColor(30, 30), QColor(Qt::red));
        QVERIFY(!clipboard->mimeData()->hasUrls());
        QVERIFY(QFileInfo::exists(path));
        QVERIFY(overlay->isVisible());
        QTest::keyClick(query, Qt::Key_F3);
        auto *dialog = overlay->findChild<QDialog *>("file_preview_dialog");
        QVERIFY(dialog);
        auto *image = dialog->findChild<QWidget *>("preview_image");
        QVERIFY(image);
        QTRY_VERIFY(image->isVisible() && image->width() > 200 && image->height() > 40);
        auto *add = dialog->findChild<QPushButton *>("add_attachment");
        QVERIFY(add && add->isVisible());
        add->click();
        QCOMPARE(fixture.service->attachments->size(), 1);
        const std::unique_ptr<QMimeData> attached(fixture.service->attachments->file_data());
        QVERIFY(attached);
        QCOMPARE(normalized_path(attached->urls().first().toLocalFile()), normalized_path(selected.path));
        dialog->reject();
        QTRY_VERIFY(!overlay->findChild<QDialog *>("file_preview_dialog"));
        auto *set = quick_option(overlay, "open_attachments");
        QVERIFY(set && set->text().contains("1"));
        fixture.service->attachments->clear();
        clipboard->setText("unchanged");
        const std::unique_ptr<QMimeData> from_list(list->model()->mimeData({list->currentIndex()}));
        const std::unique_ptr<QMimeData> from_quick(quick->model()->mimeData({quick->currentIndex()}));
        const std::unique_ptr<QMimeData> from_preview(search_preview::file_data(*fixture.service, selected));
        for (const auto *data : {from_list.get(), from_quick.get(), from_preview.get(), attached.get()})
            QVERIFY(data && data->urls().size() == 1);
        QVERIFY(write_file(path, "replaced"));
        // The receiving application can request a URL long after the copy or drag started.
        for (const auto *data : {from_list.get(), from_quick.get(), from_preview.get(), attached.get()}) {
            QVERIFY(data->urls().isEmpty());
            QVERIFY(data->text().isEmpty());
            QVERIFY(data->data("text/uri-list").isEmpty());
#ifdef Q_OS_LINUX
            QVERIFY(data->data("x-special/gnome-copied-files").isEmpty());
#endif
        }
        QVERIFY(!quick->model()->mimeData({quick->currentIndex()}));
        search_preview::copy_file(*fixture.service, selected);
        QCOMPARE(clipboard->text(), QString("unchanged"));
    }
};
QTEST_MAIN(SearchResultsTest)
#include "search_results_test.moc"
