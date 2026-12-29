#include <algorithm>
#include <QAction>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QJSEngine>
#include <QLabel>
#include <QLayout>
#include <QListWidget>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QScopeGuard>
#include <QScrollArea>
#include <QScrollBar>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTextEdit>
#include <QTimer>
#include <QTranslator>
#include <QTreeView>
#include <QtTest>

#include "appearance.h"
#include "Database.h"
#include "DesktopService.h"
#include "MainWindow.h"
#include "plugin_background.h"
#include "PluginManager.h"
#include "PluginMarket.h"
#include "PluginPackage.h"
#include "PluginPresentation.h"
#include "PluginRunner.h"

class PluginJavaScriptTest : public QObject {
    Q_OBJECT
    static bool can_run_javascript() {
#ifdef Q_OS_LINUX
        const auto launcher = PluginRunner().sandbox_launcher();
        if (launcher.isEmpty())
            return false;
        QProcess probe;
        probe.start(launcher, {"--unshare-all", "--unshare-user", "--disable-userns", "--as-pid-1", "--die-with-parent",
                               "--new-session", "--uid", "65534", "--gid", "65534", "--ro-bind", "/", "/", "--",
                               "/usr/bin/true"});
        return probe.waitForFinished(3000) && probe.exitStatus() == QProcess::NormalExit && probe.exitCode() == 0;
#else
        return true;
#endif
    }

private slots:
    void page_examples_explain_missing_features_on_older_hosts() {
        const QDir examples(QString::fromUtf8(SAMPLE_JS_DIR));
        for (const auto &name : QStringList{"javascript-pages", "short-search"}) {
            QFile script(examples.filePath("../" + name + "/main.js"));
            QVERIFY(script.open(QIODevice::ReadOnly));
            const auto code = QString::fromUtf8(script.readAll());
            for (const bool describe : {false, true}) {
                QJSEngine engine;
                const auto setup = QStringLiteral(R"(
                    var message;
                    var foradeck = {ui: {panels: {publish: panel => message = panel.elements[0].text}}};
                )");
                QVERIFY(!engine.evaluate(setup).isError());
                if (describe)
                    QVERIFY(!engine.evaluate("foradeck.describe = () => ({then: done => done({features: []})});")
                                 .isError());
                const auto result = engine.evaluate(code);
                QVERIFY2(!result.isError(), qPrintable(result.toString()));
                QVERIFY(engine.globalObject().property("message").toString().contains("ui.pages"));
            }
        }
    }

    void theme_background_is_chosen_locally_and_resettable() {
        if (!can_run_javascript())
            QSKIP("This environment cannot create the required bubblewrap namespaces");
        QTemporaryDir profile;
        QTemporaryDir source;
        QVERIFY(profile.isValid() && source.isValid());
        const auto restore = qScopeGuard([was_disabled = QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs)] {
            QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, was_disabled);
        });
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        const QDir root(profile.path());
        QVERIFY(root.mkpath("addons/test"));
        const QDir target(root.filePath("addons/test"));
        for (const auto *name : {"manifest.json", "main.js"})
            QVERIFY(QFile::copy(QDir(QString::fromUtf8(SAMPLE_JS_DIR)).filePath(name), target.filePath(name)));
        const auto package = foradeck::read_plugin_package(target.filePath("manifest.json"));
        QVERIFY(package.error.isEmpty());
        QSettings approvals(profile.filePath("plugin-authorizations.ini"), QSettings::IniFormat);
        const auto prefix = "packages/" + package.id + "/";
        approvals.setValue(prefix + "digest", package.digest.toHex());
        approvals.setValue(prefix + "enabled", true);
        approvals.sync();
        const auto path = source.filePath("private image.png");
        QImage photo(84, 84, QImage::Format_RGB32);
        photo.fill(Qt::white);
        photo.setText("Description", "do-not-export");
        QVERIFY(photo.save(path));
        QFile invalid(source.filePath("invalid.png"));
        QVERIFY(invalid.open(QIODevice::WriteOnly));
        QVERIFY(invalid.write("<svg xmlns=\"http://www.w3.org/2000/svg\"/>") > 0);
        invalid.close();
        const auto db = profile.filePath("foradeck.db");
        {
            Database database(db);
            app_record app;
            app.name = "Foreground text";
            app.path = QCoreApplication::applicationFilePath();
            database.save_application(app);
        }
        for (bool reopened : {false, true}) {
            DesktopService service(nullptr, profile.path(), db);
            service.settings.setValue("appearance/theme", "dark");
            service.settings.setValue("appearance/plugin_theme", package.id);
            service.settings.setValue("appearance/animations", false);
            service.settings.setValue("onboarding/completed", true);
            MainWindow window(service);
            // This fixture publishes a panel, so waiting for a startup theme would always hit the deadline.
            window.show();
            auto *presentation = service.findChild<PluginPresentation *>();
            auto *list = window.findChild<QTreeView *>("application_list");
            auto *page = window.findChild<QWidget *>("plugins_page");
            QVERIFY(presentation && page && list);
            QTRY_VERIFY(service.is_ready() && list->isVisible());
            const auto background = [&] {
                const auto image = list->viewport()->grab().toImage();
                return image.pixelColor(image.width() / 2, image.height() - 8);
            };
            const auto original = background();
            const QJsonObject theme{{"wallpaper", QJsonObject{{"image", QJsonObject{}}, {"opacity", 60}}}};
            QVERIFY(presentation->publish(package.id, "ui.themes.publish", {{"theme", theme}}).contains("result"));
            const auto choose = [&] { return page->findChild<QPushButton *>("choose_plugin_background"); };
            QTRY_VERIFY(choose());
            const auto apply_image = [&](const QString &file) {
                choose()->click();
                auto *picker = window.findChild<QFileDialog *>();
                QVERIFY(picker);
                picker->selectFile(file);
                QVERIFY(QMetaObject::invokeMethod(picker, "accept"));
                QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            };
            if (!reopened) {
                QCOMPARE(background(), original);
                apply_image(path);
            }
            QTRY_VERIFY(background() != original);
            const auto applied = background();
            QVERIFY(applied.red() > original.red());
            QVERIFY(applied.red() < 100);
            QVERIFY(!presentation->image_theme().contains("wallpaper"));
            QVERIFY(!approvals.contains(prefix + "grants"));
            const auto copies = QDir(root.filePath("plugin-backgrounds")).entryInfoList(QDir::Files);
            QCOMPARE(copies.size(), 1);
            QVERIFY(QImage(copies.first().filePath()).text("Description").isEmpty());
            if (!reopened) {
                QSignalSpy messages(&service, &DesktopService::message);
                apply_image(invalid.fileName());
                QTRY_VERIFY(!messages.isEmpty());
                QCOMPARE(background(), applied);
                presentation->remove(package.id);
                QCOMPARE(background(), original);
            }
        }
        // A changed package cannot use the old private picture, but its owner can still remove the copy.
        QFile manifest(target.filePath("manifest.json"));
        QVERIFY(manifest.open(QIODevice::Append));
        QCOMPARE(manifest.write(" "), 1);
        manifest.close();
        const auto replacement = foradeck::read_plugin_package(manifest.fileName());
        QVERIFY(!replacement.digest.isEmpty() && replacement.digest != package.digest);
        approvals.setValue(prefix + "digest", replacement.digest.toHex());
        approvals.sync();
        DesktopService service(nullptr, profile.path(), db);
        MainWindow window(service);
        window.show();
        auto *page = window.findChild<QWidget *>("plugins_page");
        auto *list = window.findChild<QTreeView *>("application_list");
        auto *presentation = service.findChild<PluginPresentation *>();
        QVERIFY(page && list && presentation);
        QTRY_VERIFY(service.is_ready());
        QTRY_VERIFY(list->isVisible());
        const QJsonObject theme{{"wallpaper", QJsonObject{{"image", QJsonObject{}}}}};
        QVERIFY(presentation->publish(package.id, "ui.themes.publish", {{"theme", theme}}).contains("result"));
        QTRY_VERIFY(page->findChild<QPushButton *>("choose_plugin_background"));
        QVERIFY(!presentation->has_background("library"));
        auto *clear = page->findChild<QPushButton *>("clear_plugin_background");
        QVERIFY(clear && clear->isEnabled());
        clear->click();
        QTRY_VERIFY(QDir(root.filePath("plugin-backgrounds")).entryList(QDir::Files).isEmpty());
        QVERIFY(QFileInfo::exists(path));
    }

    void authoring_tools_export_the_embedded_guide_without_touching_permissions() {
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        QTranslator translator;
        QTranslator widgets;
        const auto translation = qEnvironmentVariable("FORADECK_TEST_TRANSLATION");
        if (!translation.isEmpty()) {
            QVERIFY(translator.load(translation));
            QVERIFY(widgets.load(QFileInfo(translation).dir().filePath("qt_widgets_ru.qm")));
            qApp->installTranslator(&translator);
            qApp->installTranslator(&widgets);
        }
        const auto restore = qScopeGuard([was_disabled = QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs)] {
            QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, was_disabled);
        });
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        DesktopService service(nullptr, profile.path(), profile.filePath("foradeck.db"));
        service.settings.setValue(
            "appearance/theme", qEnvironmentVariable("FORADECK_TEST_THEME", translation.isEmpty() ? "dark" : "light"));
        service.settings.setValue("appearance/text_scale", qEnvironmentVariable("FORADECK_TEST_SCALE", "100").toInt());
        appearance::apply(service.settings);
        QWidget host;
        PluginManager manager(service, host);
        auto *page = manager.create_page(&host);
        auto *open = page->findChild<QPushButton *>("plugin_authoring");
        QVERIFY(open);
        page->resize(appearance::scaled(service.settings, 540), appearance::scaled(service.settings, 720));
        page->show();
        host.resize(page->size());
        host.show();
        QCoreApplication::processEvents();
        QVERIFY(page->rect().contains(open->geometry()));
        if (!translation.isEmpty())
            QCOMPARE(open->text(), QStringLiteral("Создать с ИИ…"));
        open->click();
        auto *dialog = page->findChild<QDialog *>("plugin_authoring_dialog");
        QVERIFY(dialog && dialog->isVisible());
        auto *config = dialog->findChild<QPlainTextEdit *>("plugin_mcp_config");
        QVERIFY(config && config->isReadOnly());
        const auto settings = QJsonDocument::fromJson(config->toPlainText().toUtf8()).object();
        const auto server = settings.value("mcpServers").toObject().value("foradeck").toObject();
        QCOMPARE(server.value("args").toArray(), QJsonArray{"--mcp"});
        QCOMPARE(QDir::fromNativeSeparators(server.value("command").toString()),
                 QCoreApplication::applicationFilePath());
        QCOMPARE(server.size(), 2);
        const auto captures = qEnvironmentVariable("FORADECK_TEST_CAPTURES");
        if (!captures.isEmpty()) {
            QCoreApplication::processEvents();
            const auto language = translation.isEmpty() ? "en" : "ru";
            QVERIFY(dialog->grab().save(QDir(captures).filePath(QStringLiteral("authoring-%1.png").arg(language))));
            QVERIFY(page->grab().save(QDir(captures).filePath(QStringLiteral("plugins-%1.png").arg(language))));
        }
        const auto original_text = config->palette().color(QPalette::Text);
        QTest::keyClick(dialog, Qt::Key_Escape);
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(!page->findChild<QDialog *>("plugin_authoring_dialog"));

        auto *presentation = service.findChild<PluginPresentation *>();
        QVERIFY(presentation);
        const QJsonObject palette{{"background", "#1c1526"},
                                  {"surface", "#2d223a"},
                                  {"text", "#f3ecfa"},
                                  {"accent", "#bc94eb"},
                                  {"accentText", "#251535"}};
        const QJsonObject surfaces{{"popups", QJsonObject{{"palette", palette}}}};
        QVERIFY(presentation->publish("custom", "ui.themes.publish", {{"theme", QJsonObject{{"surfaces", surfaces}}}})
                    .contains("result"));
        service.settings.setValue("appearance/plugin_theme", "custom");
        emit service.appearance_changed();
        open->click();
        QCoreApplication::processEvents();
        dialog = page->findChild<QDialog *>("plugin_authoring_dialog");
        QVERIFY(dialog && dialog->isVisible());
        config = dialog->findChild<QPlainTextEdit *>("plugin_mcp_config");
        auto *save = dialog->findChild<QPushButton *>("save_plugin_guide");
        QVERIFY(save && config && config->isReadOnly());
        QCOMPARE(dialog->property("foradeckPluginCaptionColor").value<QColor>(), QColor("#1c1526"));
        QCOMPARE(config->palette().color(QPalette::Text), QColor("#f3ecfa"));
        QCOMPARE(save->palette().color(QPalette::Button), QColor("#bc94eb"));
        if (!captures.isEmpty())
            QVERIFY(dialog->grab().save(QDir(captures).filePath("authoring-themed.png")));
        auto *copy = dialog->findChild<QPushButton *>("copy_plugin_config");
        auto *area = dialog->findChild<QScrollArea *>("plugin_authoring_content");
        QVERIFY(copy && area);
        dialog->resize(380, 330);
        QCoreApplication::processEvents();
        QCOMPARE(area->horizontalScrollBar()->maximum(), 0);
        QVERIFY(dialog->rect().contains(copy->geometry()));
        config->setFocus();
        QTest::keyClick(config, Qt::Key_Tab);
        QVERIFY(copy->hasFocus());
        if (QGuiApplication::platformName() == "offscreen") {
            QTest::keyClick(copy, Qt::Key_Space);
            QCOMPARE(QApplication::clipboard()->text(), config->toPlainText());
        }
        if (!captures.isEmpty())
            QVERIFY(dialog->grab().save(QDir(captures).filePath("authoring-narrow.png")));
        const auto path = profile.filePath("Example guide.md");
        save->click();
        auto *picker = dialog->findChild<QFileDialog *>();
        QVERIFY(picker);
        QVERIFY(dialog->property("foradeckPluginThemeScope").isValid());
        QVERIFY(!picker->property("foradeckPluginThemeScope").isValid());
        QTRY_VERIFY(!service.library_path().isEmpty());
        const auto protected_path = profile.filePath("activity-test.json");
        QVERIFY(!QFileInfo::exists(protected_path));
        emit picker->fileSelected(protected_path);
        QVERIFY(dialog->isVisible());
        QVERIFY(!QFileInfo::exists(protected_path));
        picker->reject();
        QVERIFY(dialog->isVisible());
        QVERIFY(!QFileInfo::exists(path));
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        presentation->remove("custom");
        QCOMPARE(config->palette().color(QPalette::Text), original_text);
        QVERIFY(!dialog->property("foradeckPluginCaptionColor").isValid());
        save->click();
        picker = dialog->findChild<QFileDialog *>();
        QVERIFY(picker);
        picker->selectFile(path);
        QVERIFY(QMetaObject::invokeMethod(picker, "accept"));
        QTRY_VERIFY(QFileInfo::exists(path));
        QFile saved(path);
        QFile embedded(":/authoring/docs/plugin-authoring.md");
        QVERIFY(saved.open(QIODevice::ReadOnly));
        QVERIFY(embedded.open(QIODevice::ReadOnly));
        const auto manual = saved.readAll();
        QCOMPARE(manual, embedded.readAll());
        QVERIFY(!manual.isEmpty());
        QVERIFY(!manual.contains(profile.path().toUtf8()));
        QVERIFY(foradeck::scan_plugin_packages(profile.path()).isEmpty());
        QVERIFY(!QFileInfo::exists(profile.filePath("plugin-authorizations.ini")));
    }

    void extended_api_limits_data_and_requires_a_button_for_proposals() {
        if (!can_run_javascript())
            QSKIP("This environment cannot create the required bubblewrap namespaces");
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        const QDir root(profile.path());
        QVERIFY(root.mkpath("addons/panel"));
        const QDir target(root.filePath("addons/panel"));
        QFile manifest(target.filePath("manifest.json"));
        QVERIFY(manifest.open(QIODevice::WriteOnly));
        QVERIFY(manifest.write(R"({"id":"test.panel","name":"Panel","kind":"js","api_version":1,"version":"1"})") > 0);
        manifest.close();
        QFile script(target.filePath("main.js"));
        QVERIFY(script.open(QIODevice::WriteOnly));
        const QByteArray source = R"JS(
            const ui = foradeck.ui;
            function show(title) {
                return ui.publish({panel: {title, elements: [
                    {type: "checkbox", id: "mode", text: "Mode", value: false},
                    {type: "button", id: "submit", text: "Submit", enabled: false}
                ]}});
            }
            foradeck.describe().then(info => {
                if (info.grants.join(",") !== "workspaces.read" || info.language !== "ru" ||
                    !info.regions.library || info.apiVersion !== 1 || !Object.isFrozen(ui))
                    throw new Error("Unexpected capabilities");
                return foradeck.workspaces.count({query: "demo"});
            }).then(count => {
                if (count !== 0) throw new Error("Expected an empty catalog");
                return foradeck.catalog.applications.count().then(() => {}, error => {
                    if (error.code === "permission_denied")
                        return ui.validate({panel: {title: "Bad", elements: [{type: "html"}]}}).catch(problem => {
                            if (problem.code === "invalid_input" && problem.path === "panel.elements[0]" && problem.reason)
                                return show("Ready for changes");
                        });
                });
            });
            ui.panels.onInteraction(event => {
                if (event.type === "change" && event.value !== true) return;
                foradeck.catalog.tags.proposeCreate({name: "New"}).catch(error => {
                    show(event.type + " " + error.code).then(() => ui.panels.update({submit: {enabled: true}}));
                });
            });
        )JS";
        QCOMPARE(script.write(source), source.size());
        script.close();
        const auto package = foradeck::read_plugin_package(manifest.fileName());
        QVERIFY(package.error.isEmpty());
        QSettings approvals(profile.filePath("plugin-authorizations.ini"), QSettings::IniFormat);
        approvals.setValue("packages/test.panel/digest", package.digest.toHex());
        approvals.setValue("packages/test.panel/grants", QStringList{"workspaces.read"});
        approvals.setValue("packages/test.panel/enabled", true);
        approvals.sync();
        DesktopService service(nullptr, profile.path(), profile.filePath("foradeck.db"));
        service.settings.setValue("interface/language", "ru");
        QWidget window;
        PluginManager manager(service, window);
        auto *page = manager.create_page(&window);
        auto *details = page->findChild<QScrollArea *>("plugin_details");
        QVERIFY(details);
        const auto current_panel = [&](const QString &title) -> QWidget * {
            auto *panel = details->widget()->findChild<QWidget *>("plugin_panel");
            if (panel)
                for (auto *label : panel->findChildren<QLabel *>())
                    if (label->text() == title)
                        return panel;
            return nullptr;
        };
        QTRY_VERIFY(service.is_ready());
        QTRY_VERIFY(current_panel("Ready for changes"));
        auto *box = current_panel("Ready for changes")->findChild<QCheckBox *>();
        QVERIFY(box);
        box->click();
        QTRY_VERIFY(current_panel("change interaction_required"));
        auto *button = current_panel("change interaction_required")->findChild<QPushButton *>();
        QVERIFY(button);
        QTRY_VERIFY(button->isEnabled());
        button->click();
        QTRY_VERIFY(current_panel("click permission_denied"));
        QVERIFY(!window.findChild<QDialog *>());
        QVERIFY(service.catalog().tags.isEmpty());
    }

    void sidebar_page_handles_interactions_until_disabled() {
        if (!can_run_javascript())
            QSKIP("This environment cannot create the required bubblewrap namespaces");
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        const QDir root(profile.path());
        QVERIFY(root.mkpath("addons/pages"));
        const QDir target(root.filePath("addons/pages"));
        const QDir source(QString::fromUtf8(SAMPLE_JS_DIR) + "/../javascript-pages");
        for (const auto *name : {"manifest.json", "main.js"})
            QVERIFY(QFile::copy(source.filePath(name), target.filePath(name)));
        const auto package_icon =
            QPixmap::fromImage(foradeck::read_plugin_package(target.filePath("manifest.json")).icon);
        QVERIFY(!package_icon.isNull());

        const auto translation = qEnvironmentVariable("FORADECK_TEST_TRANSLATION");
        const bool ru = !translation.isEmpty();
        QTranslator translator;
        if (ru) {
            QVERIFY(translator.load(translation));
            qApp->installTranslator(&translator);
        }
        DesktopService service(nullptr, profile.path(), profile.filePath("foradeck.db"));
        service.settings.setValue("interface/language", ru ? "ru" : "en");
        service.settings.setValue("appearance/theme", ru ? "dark" : "light");
        service.settings.setValue("appearance/animations", false);
        service.settings.setValue("onboarding/completed", true);
        service.settings.setValue("shortcuts/global", QString{});
        service.settings.setValue("shortcuts/overlay", QString{});
        MainWindow window(service);
        window.resize(1152, 840);
        window.show();
        QTRY_VERIFY(service.is_ready());
        auto *navigation = window.findChild<QScrollArea *>("navigation");
        auto *details = window.findChild<QScrollArea *>("plugin_details");
        auto *list = window.findChild<QListWidget *>("plugin_list");
        auto *presentation = service.findChild<PluginPresentation *>();
        QVERIFY(navigation && details && list && presentation);
        const auto image = [&](const QIcon &icon) { return icon.pixmap(package_icon.size(), 1.0).toImage(); };
        const auto check_package_icon = [&] {
            QVERIFY(list->currentItem());
            const auto icon = list->currentItem()->icon();
            QCOMPARE(image(icon), package_icon.toImage());
            const auto *label = details->widget()->findChild<QLabel *>("plugin_icon");
            QVERIFY(label && !label->pixmap().isNull());
            QCOMPARE(label->pixmap().toImage(), icon.pixmap(label->pixmap().size(), 1.0).toImage());
        };
        QPushButton *plugins = nullptr;
        for (auto *button : navigation->findChildren<QPushButton *>())
            if (button->property("navigation_section").toString() == "plugins")
                plugins = button;
        QVERIFY(plugins);
        const auto page_button = [navigation, ru]() -> QPushButton * {
            for (auto *button : navigation->findChildren<QPushButton *>())
                if (button->property("navigation_section").isValid() && button->text() == (ru ? "Счётчик" : "Counter"))
                    return button;
            return nullptr;
        };
        const auto toggle = [details] { return details->widget()->findChild<QCheckBox *>(); };
        plugins->click();
        QTRY_VERIFY(toggle() && toggle()->isVisible() && !toggle()->isChecked());
        check_package_icon();
        QVERIFY(!page_button());
        toggle()->click();
        QTRY_VERIFY(page_button() && page_button()->isVisible() &&
                    page_button()->mapTo(navigation, QPoint()).y() > plugins->mapTo(navigation, QPoint()).y());
        const auto section = page_button()->property("navigation_section").toString();
        const auto page_icon = image(presentation->pages().value(section).icon);
        QVERIFY(!page_icon.isNull() && page_icon != package_icon.toImage());
        QCOMPARE(image(page_button()->icon()), page_icon);
        page_button()->click();
        QTRY_VERIFY(page_button() && page_button()->isChecked() && !details->isVisible());
        auto *panel = window.findChild<QWidget *>("plugin_panel");
        QVERIFY(panel && panel->isVisible());
        const auto subtitle =
            ru ? "При перезапуске Fora.Deck счётчик обнуляется." : "The count resets when you restart Fora.Deck.";
        QVERIFY(std::ranges::any_of(panel->findChildren<QLabel *>(), [subtitle](const QLabel *label) {
            return label->isVisible() && label->text() == subtitle;
        }));
        QPointer<QLabel> status;
        for (auto *label : panel->findChildren<QLabel *>())
            if (label->text() == "0")
                status = label;
        const auto actions = panel->findChildren<QPushButton *>();
        QCOMPARE(actions.size(), 2);
        QVERIFY(status && status->isVisible() && !actions.last()->isEnabled());
        QVERIFY(!actions.first()->icon().isNull() && !actions.last()->icon().isNull());
        QTRY_VERIFY(actions.first()->mapTo(panel, actions.first()->rect().topRight()).x() <
                    actions.last()->mapTo(panel, QPoint()).x());
        actions.first()->click();
        QTRY_VERIFY(status && status->text() == "1");
        QVERIFY(actions.last()->isEnabled());
        const auto directory = qEnvironmentVariable("FORADECK_TEST_CAPTURES");
        if (!directory.isEmpty())
            QVERIFY(window.grab().save(QDir(directory).filePath(ru ? "counter-ru.png" : "counter-en.png")));
        actions.last()->click();
        QTRY_VERIFY(status && status->text() == "0");
        QVERIFY(!actions.last()->isEnabled());

        plugins->click();
        QTRY_VERIFY(toggle() && toggle()->isVisible() && toggle()->isChecked());
        if (!directory.isEmpty())
            QVERIFY(window.grab().save(QDir(directory).filePath(ru ? "counter-list-ru.png" : "counter-list-en.png")));
        service.settings.setValue("appearance/theme", ru ? "light" : "dark");
        emit service.appearance_changed();
        QCoreApplication::processEvents();
        QVERIFY(page_button());
        QCOMPARE(image(page_button()->icon()), page_icon);
        QVERIFY(toggle() && toggle()->isChecked());
        toggle()->click();
        QTRY_VERIFY(!page_button());
        check_package_icon();
    }

    void startup_theme_first_frame_data() {
        QTest::addColumn<QString>("mode");
        for (const auto *mode : {"built-in", "published", "expired", "disabled", "missing", "worker-failure", "violet"})
            QTest::newRow(mode) << QString::fromLatin1(mode);
    }

    void startup_theme_first_frame() {
        QFETCH(QString, mode);
        if (mode == "violet" && !can_run_javascript())
            QSKIP("The platform sandbox is not available in this test environment.");

        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        const QDir root(profile.path());
        QVERIFY(root.mkpath("addons/sample"));
        const QDir target(root.filePath("addons/sample"));
        const QDir source(mode == "violet"
                              ? QDir(QString::fromUtf8(SAMPLE_JS_DIR)).absoluteFilePath("../javascript-violet-theme")
                              : QString::fromUtf8(SAMPLE_JS_DIR));
        for (const auto *name : {"manifest.json", "main.js"})
            QVERIFY(QFile::copy(source.filePath(name), target.filePath(name)));
        if (mode == "worker-failure") {
            QFile entry(target.filePath("main.js"));
            QVERIFY(entry.open(QIODevice::WriteOnly | QIODevice::Truncate));
            QVERIFY(entry.write("throw new Error('test startup failure');") > 0);
        }
        const auto package = foradeck::read_plugin_package(target.filePath("manifest.json"));
        QVERIFY2(package.error.isEmpty(), qPrintable(package.error));
        QSettings approvals(profile.filePath("plugin-authorizations.ini"), QSettings::IniFormat);
        const auto prefix = "packages/" + package.id + "/";
        approvals.setValue(prefix + "digest", package.digest.toHex());
        approvals.setValue(prefix + "enabled", mode != "disabled");
        approvals.sync();
        QSettings settings(profile.filePath("settings.ini"), QSettings::IniFormat);
        settings.setValue("appearance/theme", "light");
        if (mode != "built-in")
            settings.setValue("appearance/plugin_theme", mode == "missing" ? "missing.theme" : package.id);
        settings.setValue("onboarding/completed", true);
        settings.sync();

        QElapsedTimer elapsed;
        elapsed.start();
        DesktopService service(nullptr, profile.path(), profile.filePath("foradeck.db"));
        class FirstFrame final : public MainWindow {
        public:
            using MainWindow::MainWindow;
            PluginPresentation *presentation = nullptr;
            QColor favorite;
            QColor background;
            qint64 first_show = -1;
            const QElapsedTimer *elapsed = nullptr;

        protected:
            void showEvent(QShowEvent *event) override {
                if (first_show < 0) {
                    first_show = elapsed->elapsed();
                    favorite = presentation->favorite_color();
                    background = QApplication::palette().color(QPalette::Window);
                }
                MainWindow::showEvent(event);
            }
        };
        FirstFrame window(service);
        auto *presentation = service.findChild<PluginPresentation *>();
        QVERIFY(presentation);
        window.presentation = presentation;
        window.elapsed = &elapsed;
        const auto before_start = elapsed.elapsed();
        // Keep fixture construction outside the publication window on slow debug builds.
        window.start({}, QDeadlineTimer(mode == "expired" ? 0 : 5000, Qt::PreciseTimer));
        const auto fixture_palette = [=] {
            // Exercise the real renderer and window independently of process isolation in CI.
            const QJsonObject palette{{"background", "#222244"}, {"surface", "#333355"},    {"text", "#ffffff"},
                                      {"accent", "#aabbff"},     {"accentText", "#222244"}, {"favorite", "#fed123"}};
            const QJsonObject theme{{"palette", palette}, {"branding", QJsonObject{{"color", "#fed123"}}}};
            QVERIFY(presentation->publish(package.id, "ui.themes.publish", {{"theme", theme}}).contains("result"));
        };
        if (mode == "published") {
            QVERIFY(!window.isVisible());
            fixture_palette();
        } else if (mode != "violet" && mode != "worker-failure") {
            // Built-in, unknown, disabled and expired selections do not wait for a worker.
            QVERIFY(window.isVisible());
        }
        QTRY_VERIFY(window.isVisible());
        qInfo().nospace() << "First show: " << window.first_show << " ms; window.start at " << before_start << " ms";
        if (mode == "published" || mode == "violet") {
            QCOMPARE(window.favorite, QColor(mode == "violet" ? "#f0c48b" : "#fed123"));
            const auto directory = qEnvironmentVariable("FORADECK_TEST_CAPTURES");
            if (!directory.isEmpty())
                QVERIFY(window.grab().save(QDir(directory).filePath("startup-" + mode + ".png")));
        } else {
            QVERIFY(!window.favorite.isValid());
            QVERIFY(window.background.lightness() > 128);
        }
        if (mode == "expired") {
            const auto original = window.windowIcon().pixmap(32).toImage();
            QVERIFY(!original.isNull());
            fixture_palette();
            QTRY_COMPARE(presentation->favorite_color(), QColor("#fed123"));
            const auto themed = window.windowIcon().pixmap(32).toImage();
            QVERIFY(!themed.isNull());
            QVERIFY(themed != original);
            QCOMPARE(qApp->windowIcon().pixmap(32).toImage(), themed);
            QCOMPARE(service.settings.value("appearance/plugin_theme").toString(), package.id);
        }
    }

    void empty_plugin_cards_fit_wrapped_text() {
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        DesktopService service(nullptr, profile.path(), profile.filePath("foradeck.db"));
        QWidget host;
        PluginManager manager(service, host);
        for (const int scale : {100, 150, 200}) {
            service.settings.setValue("appearance/text_scale", scale);
            appearance::apply(service.settings);
            std::unique_ptr<QWidget> page(manager.create_page(nullptr));
            auto *area = page->findChild<QScrollArea *>("plugin_type_comparison");
            QVERIFY(area);
            QList<QLabel *> descriptions;
            for (auto *label : area->findChildren<QLabel *>())
                if (label->property("muted").toBool() && label->parentWidget()->property("card").toBool())
                    descriptions.append(label);
            QCOMPARE(descriptions.size(), 2);
            descriptions[0]->setText(
                QStringLiteral("Темы и расширения работают изолированно. Вы выбираете, к каким данным дать доступ."));
            descriptions[1]->setText(QStringLiteral(
                "Нативные плагины имеют полный доступ к системе. Для запуска нужны совместимая сборка и перезапуск."));
            page->show();
            for (const int width : {1840, 830, 540, 1260, 1840}) {
                page->resize(width, 720);
                QCoreApplication::processEvents();
                const bool stacked = page->contentsRect().width() - page->layout()->contentsMargins().left() -
                                         page->layout()->contentsMargins().right() <
                                     appearance::scaled(service.settings, 580);
                QTRY_COMPARE(descriptions[0]->parentWidget()->y() != descriptions[1]->parentWidget()->y(), stacked);
                QTRY_VERIFY(std::ranges::all_of(descriptions, [](const QLabel *text) {
                    return text->height() >= text->heightForWidth(text->width());
                }));
                const auto directory = qEnvironmentVariable("FORADECK_TEST_CAPTURES");
                if (!directory.isEmpty())
                    QVERIFY(page->grab().save(
                        QDir(directory).filePath(QString("plugins-%1-%2.png").arg(scale).arg(width))));
                QCOMPARE(area->horizontalScrollBar()->maximum(), 0);
            }
        }
    }

    void installed_market_package_is_selected_without_inheriting_permissions_data() {
        QTest::addColumn<bool>("missing_entry");
        QTest::addColumn<QString>("profile_change");
        QTest::newRow("normal") << false << QString{};
        QTest::newRow("restore") << true << QString{};
        QTest::newRow("reset-settings") << false << QString("reset");
        QTest::newRow("restore-profile") << true << QString("restore");
    }

    void installed_market_package_is_selected_without_inheriting_permissions() {
        QFETCH(bool, missing_entry);
        QFETCH(QString, profile_change);
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        const auto database_path = profile.filePath("foradeck.db");
        const auto settings_path = profile.filePath("plugin-authorizations.ini");
        const QString prefix = "packages/sample.theme/";
        foradeck::market_plugin plugin;
        plugin.package.id = "sample.theme";
        const QByteArray json = R"({"id":"sample.theme","name":"Theme","version":"1","api_version":1,"kind":"js"})";
        const QByteArray readme = "# Theme\n\n| Author | ForaSource |\n";
        const QByteArray script = "/* theme */";
        const QByteArray license = "MIT";
        const QMap<QString, QByteArray> files{
            {"manifest.json", json}, {"main.js", script}, {"README.md", readme}, {"LICENSE", license}};
        const auto blob = [](const QByteArray &data) {
            return QCryptographicHash::hash("blob " + QByteArray::number(data.size()) + '\0' + data,
                                            QCryptographicHash::Sha1)
                .toHex();
        };
        for (auto it = files.cbegin(); it != files.cend(); ++it)
            plugin.hashes[it.key()] = blob(it.value());
        QVERIFY(plugin.read_metadata(json, readme));
        {
            QSettings settings(settings_path, QSettings::IniFormat);
            settings.setValue(prefix + "grants", QStringList{"catalog.tags.read"});
            settings.setValue(prefix + "enabled", true);
            settings.sync();
            DesktopService service(nullptr, profile.path(), database_path);
            MainWindow window(service);
            auto *market = window.findChild<foradeck::PluginMarket *>();
            auto *page = window.findChild<QWidget *>("plugins_page");
            QVERIFY(market && page);
            auto *list = page->findChild<QListWidget *>("plugin_list");
            QVERIFY(list && list->count() == 0);
            auto *manager = window.findChild<PluginManager *>();
            QVERIFY(manager);
            manager->allow_approval_write = [] { return false; };
            emit market->downloaded(plugin, script, license);
            QVERIFY(foradeck::scan_plugin_packages(profile.path()).isEmpty());
            QCOMPARE(settings.value(prefix + "grants").toStringList(), QStringList{"catalog.tags.read"});
            QVERIFY(settings.value(prefix + "enabled").toBool());
            QVERIFY(!settings.contains(prefix + "market_digest"));
            manager->allow_approval_write = {};
            emit market->downloaded(plugin, script, license);
            QTRY_COMPARE(list->count(), 1);
            QCOMPARE(list->currentItem()->text(), QStringLiteral("Theme"));
            const auto *enabled = page->findChild<QCheckBox *>();
            QVERIFY(enabled && !enabled->isChecked());
            settings.sync();
            QVERIFY(!settings.contains(prefix + "grants"));
            QVERIFY(!settings.contains(prefix + "enabled"));
            if (!profile_change.isEmpty()) {
                QTRY_VERIFY(service.is_ready());
                const auto version = QCoreApplication::applicationVersion();
                const auto restore_version = qScopeGuard([&] { QCoreApplication::setApplicationVersion(version); });
                QCoreApplication::setApplicationVersion("1.2.3");
                settings.setValue(prefix + "grants", QStringList{"catalog.tags.read"});
                settings.setValue(prefix + "digest", "old");
                settings.setValue(prefix + "enabled", true);
                settings.sync();
                if (profile_change == "reset") {
                    QVERIFY(service.reset_settings());
                } else {
                    QTemporaryDir backups;
                    QVERIFY(backups.isValid());
                    const auto path = backups.filePath("backup.foradeckprofile");
                    QVERIFY(service.backup_profile(path));
                    QTRY_VERIFY(!service.profile_busy() && QFile::exists(path));
                    QVERIFY(service.restore_profile(path, ProfileBackup::inspect(path).fingerprint));
                    QTRY_VERIFY(!service.profile_busy() && service.restart_required());
                }
                settings.sync();
                QVERIFY(!settings.contains(prefix + "digest"));
                QVERIFY(!settings.contains(prefix + "grants"));
                QVERIFY(!settings.contains(prefix + "enabled"));
            }
        }
        DesktopService service(nullptr, profile.path(), database_path);
        MainWindow window(service);
        auto *page = window.findChild<QWidget *>("plugins_page");
        QVERIFY(page);
        auto *market = window.findChild<foradeck::PluginMarket *>();
        auto *reload = page->findChild<QPushButton *>("refresh_plugins");
        QVERIFY(market && reload && page->findChild<QPushButton *>("uninstall_plugin"));
        const auto *badge = page->findChild<QLabel *>("plugin_origin");
        QVERIFY(badge);
        QCOMPARE(badge->text(), QStringLiteral("Plugin market"));
        QVERIFY(!badge->property("official").isValid());
        QVERIFY(std::ranges::any_of(page->findChildren<QLabel *>(), [](const auto *label) {
            return label->text().contains("Listed author: ForaSource") &&
                   label->text().contains("JavaScript: isolated");
        }));
        const auto answer = [page](QMessageBox::StandardButton choice) {
            QTimer::singleShot(0, page, [choice] {
                auto *dialog = qobject_cast<QMessageBox *>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                dialog->button(choice)->click();
            });
        };
        if (missing_entry) {
            const auto entry = profile.filePath("addons/sample.theme/main.js");
            QVERIFY(QFile::remove(entry));
            reload->click();
            QTRY_VERIFY(page->findChild<QPushButton *>("restore_plugin"));
            QVERIFY(!page->findChild<QPushButton *>("uninstall_plugin"));
            const auto repair = [&](QMessageBox::StandardButton choice, const QByteArray &bytes) {
                answer(choice);
                emit market->downloaded(plugin, bytes, license);
                QCoreApplication::processEvents();
            };
            repair(QMessageBox::Cancel, script);
            QVERIFY(!QFile::exists(entry));
            repair(QMessageBox::Yes, "different");
            QVERIFY(!QFile::exists(entry));
            auto &hash = plugin.hashes["main.js"];
            const auto original = hash;
            hash = blob("different");
            repair(QMessageBox::Yes, "different");
            QVERIFY(!QFile::exists(entry));
            hash = original;
            QFile local(profile.filePath("addons/sample.theme/README.md"));
            QVERIFY(local.open(QIODevice::Append));
            QCOMPARE(local.write("note"), 4);
            local.close();
            repair(QMessageBox::Yes, script);
            QVERIFY(!QFile::exists(entry));
            QVERIFY(local.open(QIODevice::ReadOnly));
            QCOMPARE(local.readAll(), readme + "note");
            local.close();
            QVERIFY(local.resize(readme.size()));
            QSettings settings(settings_path, QSettings::IniFormat);
            const auto digest = settings.value(prefix + "market_digest");
            settings.remove(prefix + "market_digest");
            settings.sync();
            reload->click();
            QTRY_VERIFY(!page->findChild<QPushButton *>("restore_plugin"));
            settings.setValue(prefix + "market_digest", digest);
            settings.setValue(prefix + "grants", QStringList{"catalog.tags.read"});
            settings.sync();
            QFile extra(profile.filePath("addons/sample.theme/notes.txt"));
            QVERIFY(extra.open(QIODevice::WriteOnly));
            extra.close();
            reload->click();
            QCoreApplication::processEvents();
            QVERIFY(!page->findChild<QPushButton *>("restore_plugin"));
            QVERIFY(extra.remove());
            reload->click();
            QTRY_VERIFY(page->findChild<QPushButton *>("restore_plugin"));
            repair(QMessageBox::Yes, script);
            QTRY_VERIFY(page->findChild<QPushButton *>("uninstall_plugin"));
            QCOMPARE(foradeck::verified_plugin_entry(foradeck::scan_plugin_packages(profile.path()).first()), script);
            settings.sync();
            QVERIFY(!settings.contains(prefix + "grants"));
            QVERIFY(!settings.contains(prefix + "enabled"));
        }
        auto *remove = page->findChild<QPushButton *>("uninstall_plugin");
        const auto copy = plugin_background::copy_path(profile.path(), plugin.package.id, true);
        QImage photo(8, 8, QImage::Format_RGB32);
        photo.fill(Qt::red);
        QVERIFY(
            plugin_background::save_image(copy, photo, foradeck::scan_plugin_packages(profile.path()).first().digest));
        answer(QMessageBox::Cancel);
        remove->click();
        QVERIFY(QFileInfo::exists(copy));
        if (profile_change.isEmpty() && !missing_entry) {
            auto *manager = window.findChild<PluginManager *>();
            QVERIFY(manager);
            const auto package = manager->packages.first();
            manager->allow_approval_write = [] { return false; };
            answer(QMessageBox::Yes);
            const auto refused = manager->uninstall(package);
            QVERIFY(refused.failed && !refused.saved && !refused.removed);
            QVERIFY(QFileInfo::exists(package.manifest_path));
            int writes = 0;
            manager->allow_approval_write = [&] { return ++writes == 1; };
            answer(QMessageBox::Yes);
            const auto partial = manager->uninstall(package);
            manager->allow_approval_write = {};
            QVERIFY(partial.failed && !partial.saved && partial.removed && !partial.running);
            QVERIFY(!manager->approvals.contains(prefix + "digest"));
            QVERIFY(manager->approvals.contains(prefix + "market_digest"));
        } else {
            answer(QMessageBox::Yes);
            remove->click();
        }
        QTRY_COMPARE(page->findChild<QListWidget *>("plugin_list")->count(), 0);
        QVERIFY(foradeck::scan_plugin_packages(profile.path()).isEmpty());
        QVERIFY(!QFileInfo::exists(copy));
    }

    void profile_change_retries_activation_cleanup_after_restart_data() {
        QTest::addColumn<bool>("restore");
        QTest::newRow("reset") << false;
        QTest::newRow("restore") << true;
    }

    void profile_change_retries_activation_cleanup_after_restart() {
        QFETCH(bool, restore);
        QTemporaryDir profile;
        QTemporaryDir backups;
        QVERIFY(profile.isValid() && backups.isValid());
        const auto version = QCoreApplication::applicationVersion();
        const auto restore_version = qScopeGuard([&] { QCoreApplication::setApplicationVersion(version); });
        QCoreApplication::setApplicationVersion("1.0.0");
        const auto database = profile.filePath("foradeck.db");
        const auto path = profile.filePath("plugin-authorizations.ini");
        const auto backup = backups.filePath("prior.foradeckprofile");
        const auto unavailable = profile.filePath("previous.ini");
        const QString prefix = "packages/sample.theme/";
        const auto has_warning = [](const QSignalSpy &messages) {
            return std::ranges::any_of(messages, [](const auto &args) {
                return args.first().toString().contains("Could not clear plugin permissions");
            });
        };
        {
            QSettings settings(path, QSettings::IniFormat);
            settings.setValue(prefix + "enabled", true);
            settings.setValue(prefix + "digest", "old");
            settings.setValue(prefix + "grants", QStringList{"catalog.tags.read"});
            settings.setValue(prefix + "market_author", "Example");
            settings.setValue(prefix + "market_digest", "installed");
            settings.sync();
            DesktopService service(nullptr, profile.path(), database);
            MainWindow window(service);
            QTRY_VERIFY(service.is_ready());
            if (restore) {
                QVERIFY(service.backup_profile(backup));
                QTRY_VERIFY(!service.profile_busy() && QFile::exists(backup));
            }
            QVERIFY(QFile::rename(path, unavailable));
            QVERIFY(QDir().mkdir(path));
            QSignalSpy messages(&service, &DesktopService::message);
            if (restore)
                QVERIFY(service.restore_profile(backup, ProfileBackup::inspect(backup).fingerprint));
            else
                QVERIFY(service.reset_settings());
            QTRY_VERIFY(!service.profile_busy() && service.restart_required());
            QTRY_VERIFY_WITH_TIMEOUT(has_warning(messages), 1500);
        }
        {
            DesktopService service(nullptr, profile.path(), database);
            QSignalSpy messages(&service, &DesktopService::message);
            MainWindow window(service);
            QTRY_VERIFY_WITH_TIMEOUT(has_warning(messages), 1500);
        }
        QVERIFY(QDir().rmdir(path));
        // Windows can preserve the timestamp on copy. Change the size so the
        // in-process INI cache reloads the file as it would on a real restart.
        QVERIFY(QFile::copy(unavailable, path));
        QFile restored(path);
        QVERIFY(restored.open(QIODevice::Append));
        QCOMPARE(restored.write("\n"), 1);
        restored.close();
        DesktopService service(nullptr, profile.path(), database);
        MainWindow window(service);
        QTRY_VERIFY(service.is_ready());
        const auto saved = profile.filePath("saved.ini");
        QVERIFY(QFile::copy(path, saved));
        QSettings settings(saved, QSettings::IniFormat);
        QVERIFY(!settings.contains(prefix + "enabled"));
        QVERIFY(!settings.contains(prefix + "digest"));
        QVERIFY(!settings.contains(prefix + "grants"));
        QCOMPARE(settings.value(prefix + "market_digest").toString(), "installed");
        QCOMPARE(settings.value(prefix + "market_author").toString(), "Example");
    }

    void region_choice_requires_saved_settings_and_can_be_retried() {
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        const auto path = profile.filePath("plugin-authorizations.ini");
        const auto database = profile.filePath("foradeck.db");
        const auto setting = QStringLiteral("appearance/regions/my_files");
        for (bool reopened : {false, true}) {
            DesktopService service(nullptr, profile.path(), database);
            MainWindow window(service);
            QTRY_VERIFY(service.is_ready());
            auto *presentation = service.findChild<PluginPresentation *>();
            auto *details = window.findChild<QScrollArea *>("plugin_details");
            QVERIFY(presentation && details);
            QWidget region;
            auto *layout = new QVBoxLayout(&region);
            layout->setSpacing(6);
            presentation->apply_region("my_files", &region);
            QVERIFY(presentation
                        ->publish("sample", "ui.regions.publishLayout",
                                  {{"region", "my_files"}, {"layout", QJsonObject{{"spacing", 13}}}})
                        .contains("result"));
            const auto selector = [details] { return details->widget()->findChild<QComboBox *>(); };
            QTRY_VERIFY(selector());
            QCOMPARE(selector()->accessibleName(), "my_files");
            if (reopened) {
                QCOMPARE(selector()->currentData().toString(), "sample");
                QCOMPARE(layout->spacing(), 13);
                continue;
            }
            QSignalSpy messages(&service, &DesktopService::message);
            QVERIFY(QDir().mkdir(path));
            selector()->setCurrentIndex(1);
            emit selector() -> activated(1);
            QCOMPARE(selector()->currentIndex(), 0);
            QCOMPARE(layout->spacing(), 6);
            QVERIFY(!messages.isEmpty());
            QVERIFY(QDir().rmdir(path));
            QVERIFY(!QSettings(path, QSettings::IniFormat).contains(setting));
            selector()->setCurrentIndex(1);
            emit selector() -> activated(1);
            QCOMPARE(layout->spacing(), 13);
            QCOMPARE(QSettings(path, QSettings::IniFormat).value(setting).toString(), "sample");
        }
    }

    void permissions_remain_editable_and_revoked_sessions_stop_until_retry() {
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        const auto path = QDir(QString::fromUtf8(SAMPLE_JS_DIR)).filePath("manifest.json");
        const auto package = foradeck::read_plugin_package(path);
        QVERIFY2(package.error.isEmpty(), qPrintable(package.error));
        const auto prefix = "packages/" + package.id + "/";
        const auto settings_path = profile.filePath("plugin-authorizations.ini");
        DesktopService service(nullptr, profile.path(), profile.filePath("foradeck.db"));
        QWidget window;
        PluginManager manager(service, window);
        QTRY_VERIFY(service.is_ready());
        int starts = 0;
        manager.start_script = [&](PluginRunner &, const QByteArray &) {
            ++starts;
            return true;
        };
        manager.allow_approval_write = [] { return false; };
        QVERIFY(!manager.save_external_manifests({path}));
        QVERIFY(manager.packages.isEmpty());
        QVERIFY(!manager.approvals.contains("sources/external_manifests"));
        manager.allow_approval_write = {};
        QVERIFY(manager.save_external_manifests({path}));
        QVERIFY(manager.set_enabled(package.id, true).saved);
        QVERIFY(manager.set_grants(package, {"workspaces.read"}).isEmpty());
        QCOMPARE(starts, 2);
        auto *page = manager.create_page(&window);
        const auto busy = [&](bool active) {
            service.profile_status = active ? operation_state::loading : operation_state::ready;
            emit service.profile_state_changed();
        };
        busy(true);
        auto *area = page->findChild<QScrollArea *>("plugin_details");
        QVERIFY(area);
        const auto edit = [area] { return area->widget()->findChild<QPushButton *>("edit_plugin_permissions"); };
        const auto remove = [area] { return area->widget()->findChild<QPushButton *>("remove_plugin_manifest"); };
        QVERIFY(edit() && !edit()->isEnabled());
        QVERIFY(remove() && !remove()->isEnabled());
        busy(false);
        QVERIFY(edit() && edit()->isEnabled());
        QVERIFY(remove() && remove()->isEnabled());
        QTimer::singleShot(0, page, [&] {
            auto *dialog = page->findChild<QDialog *>("plugin_permissions");
            QVERIFY(dialog);
            auto reject = qScopeGuard([dialog] { dialog->reject(); });
            auto *read = dialog->findChild<QCheckBox *>("workspaces.read");
            auto *error = dialog->findChild<QLabel *>("plugin_permissions_error");
            auto *buttons = dialog->findChild<QDialogButtonBox *>();
            QVERIFY(read && read->isChecked() && buttons && error);
            read->setChecked(false);
            auto *save = buttons->button(QDialogButtonBox::Save);
            busy(true);
            save->click();
            QVERIFY(dialog->isVisible() && error->isVisible() && !error->text().isEmpty());
            QVERIFY(!manager.sessions.contains(package.id));
            busy(false);
            manager.synchronize();
            QCOMPARE(starts, 2);
            manager.allow_approval_write = [] { return false; };
            save->click();
            QVERIFY(dialog->isVisible() && !read->isChecked());
            QVERIFY(!manager.sessions.contains(package.id));
            QVERIFY(manager.grants(package).contains("workspaces.read"));
            manager.allow_approval_write = {};
            save->click();
            QCOMPARE(dialog->result(), int(QDialog::Accepted));
            reject.dismiss();
        });
        edit()->click();
        QCOMPARE(starts, 3);
        QVERIFY(manager.sessions.contains(package.id));
        QVERIFY(manager.grants(package).isEmpty());
        QVERIFY(QSettings(settings_path, QSettings::IniFormat).value(prefix + "grants").toStringList().isEmpty());
        // A start failure may arrive synchronously, before start() itself returns false.
        QVERIFY(manager.set_enabled(package.id, false).saved);
        manager.start_script = [](PluginRunner &runner, const QByteArray &) {
            emit runner.failed("Bubblewrap is missing");
            return false;
        };
        QVERIFY(manager.set_enabled(package.id, true).saved);
        QTRY_VERIFY(std::ranges::any_of(area->widget()->findChildren<QLabel *>(),
                                        [](const auto *label) { return label->text() == "Bubblewrap is missing"; }));
        QVERIFY(!manager.sessions.contains(package.id));
    }

    void permission_presets_and_manual_changes_are_staged_until_saved() {
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        const QDir root(profile.path());
        QVERIFY(root.mkpath("addons/sample"));
        const QDir target(root.filePath("addons/sample"));
        const QDir source(QString::fromUtf8(SAMPLE_JS_DIR));
        for (const auto *name : {"manifest.json", "main.js"})
            QVERIFY(QFile::copy(source.filePath(name), target.filePath(name)));
        const auto package = foradeck::read_plugin_package(target.filePath("manifest.json"));
        QVERIFY2(package.error.isEmpty(), qPrintable(package.error));

        QSettings approvals(profile.filePath("plugin-authorizations.ini"), QSettings::IniFormat);
        const auto prefix = "packages/" + package.id + "/";
        approvals.setValue(prefix + "digest", package.digest.toHex());
        approvals.sync();

        DesktopService service(nullptr, profile.path(), profile.filePath("foradeck.db"));
        MainWindow window(service);
        auto *page = window.findChild<QWidget *>("plugins_page");
        auto *presentation = service.findChild<PluginPresentation *>();
        QVERIFY(page && presentation);
        QVERIFY(!page->findChild<QCheckBox *>("catalog.applications.remove"));
        const QJsonObject palette{{"background", "#15111d"},
                                  {"surface", "#231a2e"},
                                  {"text", "#f3ecfa"},
                                  {"accent", "#bc94eb"},
                                  {"accentText", "#251535"}};
        auto popup_palette = palette;
        popup_palette["background"] = "#181c24";
        popup_palette["accent"] = "#a0d0ff";
        service.settings.setValue("appearance/plugin_theme", "test.theme");
        for (const bool save : {false, true}) {
            QJsonObject theme{{"palette", palette}};
            if (save)
                theme["surfaces"] = QJsonObject{{"popups", QJsonObject{{"palette", popup_palette}}}};
            QVERIFY(presentation->publish("test.theme", "ui.themes.publish", {{"theme", theme}}).contains("result"));
            emit service.appearance_changed();
            const auto &expected = save ? popup_palette : palette;
            auto *edit = page->findChild<QPushButton *>("edit_plugin_permissions");
            QVERIFY(edit);
            QTimer::singleShot(0, page, [&] {
                auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                auto reject = qScopeGuard([dialog] { dialog->reject(); });
                QCOMPARE(dialog->objectName(), QStringLiteral("plugin_permissions"));
                auto *preset = dialog->findChild<QComboBox *>("permission_preset");
                auto *tabs = dialog->findChild<QTabBar *>();
                auto *remove = dialog->findChild<QCheckBox *>("catalog.applications.remove");
                auto *read = dialog->findChild<QCheckBox *>("catalog.applications.read");
                const auto *buttons = dialog->findChild<QDialogButtonBox *>();
                QVERIFY(preset && tabs && remove && read && buttons);
                auto *save_button = buttons->button(QDialogButtonBox::Save);
                const auto pixel = [](QWidget &widget, const QPoint &point) {
                    const auto image = widget.grab().toImage();
                    return image.pixelColor((QPointF(point) * image.devicePixelRatio()).toPoint());
                };
                QCOMPARE(pixel(*dialog, {3, 3}), QColor(expected.value("background").toString()));
                QCOMPARE(pixel(*save_button, {save_button->width() / 2, 5}),
                         QColor(expected.value("accent").toString()));
                QCOMPARE(pixel(*tabs, {tabs->tabRect(0).center().x(), tabs->tabRect(0).top() + 4}),
                         QColor(expected.value("accent").toString()));
                QCOMPARE(preset->currentIndex(), 0);
                preset->setCurrentIndex(1);
                emit preset->activated(1);
                tabs->setCurrentIndex(1);
                auto *scroll = dialog->findChild<QScrollArea *>();
                QVERIFY(scroll);
                auto *bar = scroll->verticalScrollBar();
                QTRY_VERIFY(bar->maximum() > 0);
                bar->setValue(bar->maximum());
                tabs->setCurrentIndex(0);
                QCOMPARE(bar->value(), 0);
                QVERIFY(
                    scroll->viewport()->rect().contains(preset->mapTo(scroll->viewport(), preset->rect().center())));
                tabs->setCurrentIndex(1);
                QVERIFY(read->isChecked());
                QVERIFY(!remove->isChecked());
                remove->setChecked(true);
                QCOMPARE(preset->currentIndex(), -1);
                approvals.sync();
                QVERIFY(approvals.value(prefix + "grants").toStringList().isEmpty());
                if (save)
                    save_button->click();
                else
                    dialog->reject();
                reject.dismiss();
            });
            edit->click();
            approvals.sync();
            const auto grants = approvals.value(prefix + "grants").toStringList();
            if (save) {
                QCOMPARE(grants.size(), 6);
                QVERIFY(grants.contains("catalog.applications.remove"));
                QVERIFY(grants.contains("catalog.tags.read"));
            } else {
                QVERIFY(grants.isEmpty());
            }
        }
    }

    void remembers_external_manifest_when_reopening_profile_data() {
        QTest::addColumn<bool>("reset");
        QTest::newRow("reopen") << false;
        QTest::newRow("reset-settings") << true;
    }

    void remembers_external_manifest_when_reopening_profile() {
        QFETCH(bool, reset);
        QTemporaryDir profile;
        QTemporaryDir external;
        QVERIFY(profile.isValid());
        QVERIFY(external.isValid());
        const QDir source(QString::fromUtf8(SAMPLE_JS_DIR));
        const auto manifest = external.filePath("sample manifest.json");
        QVERIFY(QFile::copy(source.filePath("manifest.json"), manifest));
        QVERIFY(QFile::copy(source.filePath("main.js"), external.filePath("main.js")));
        const auto database_path = profile.filePath("foradeck.db");

        const bool native_dialogs_disabled = QCoreApplication::testAttribute(Qt::AA_DontUseNativeDialogs);
        QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs);
        const auto restore_dialogs = qScopeGuard([native_dialogs_disabled] {
            QCoreApplication::setAttribute(Qt::AA_DontUseNativeDialogs, native_dialogs_disabled);
        });
        {
            DesktopService service(nullptr, profile.path(), database_path);
            MainWindow window(service);
            auto *page = window.findChild<QWidget *>("plugins_page");
            QVERIFY(page);
            auto *list = page->findChild<QListWidget *>("plugin_list");
            auto *add = page->findChild<QPushButton *>("add_plugin_manifest");
            QVERIFY(list);
            QVERIFY(add);
            QCOMPARE(list->count(), 0);
            auto *comparison = page->findChild<QWidget *>("plugin_type_comparison");
            QVERIFY(comparison);
            QVERIFY(comparison->isVisibleTo(page));
            QVERIFY(!list->isVisibleTo(page));

            QTimer::singleShot(0, page, [&] {
                auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget());
                QVERIFY(dialog);
                dialog->selectFile(manifest);
                QVERIFY(QMetaObject::invokeMethod(dialog, "accept"));
            });
            QTimer dialog_timeout;
            dialog_timeout.setSingleShot(true);
            connect(&dialog_timeout, &QTimer::timeout, page, [] {
                if (auto *dialog = qobject_cast<QFileDialog *>(QApplication::activeModalWidget()))
                    dialog->reject();
            });
            dialog_timeout.start(3000);
            add->click();
            dialog_timeout.stop();
            QTRY_COMPARE(list->count(), 1);
            QVERIFY(!comparison->isVisibleTo(page));
            QVERIFY(list->isVisibleTo(page));
            auto *enabled = page->findChild<QCheckBox *>();
            QVERIFY(enabled);
            QVERIFY(enabled->isEnabled());
            QVERIFY(!enabled->isChecked());
            if (reset) {
                QTRY_VERIFY(service.is_ready());
                QVERIFY(service.reset_settings());
            }
        }
        {
            DesktopService service(nullptr, profile.path(), database_path);
            MainWindow window(service);
            auto *page = window.findChild<QWidget *>("plugins_page");
            QVERIFY(page);
            auto *list = page->findChild<QListWidget *>("plugin_list");
            QVERIFY(list);
            QCOMPARE(list->count(), 1);
            auto *enabled = page->findChild<QCheckBox *>();
            QVERIFY(enabled);
            QVERIFY(enabled->isEnabled());
            QVERIFY(!enabled->isChecked());
            QVERIFY(QFile::remove(manifest));
            auto *refresh = page->findChild<QPushButton *>("refresh_plugins");
            QVERIFY(refresh);
            refresh->click();
            const auto is_unavailable = [page] {
                const auto *enabled = page->findChild<QCheckBox *>();
                return enabled && !enabled->isEnabled();
            };
            QTRY_VERIFY(is_unavailable());
            auto *remove = page->findChild<QPushButton *>("remove_plugin_manifest");
            QVERIFY(remove);
            remove->click();
            QTRY_COMPARE(list->count(), 0);
            auto *comparison = page->findChild<QWidget *>("plugin_type_comparison");
            QVERIFY(comparison);
            QVERIFY(comparison->isVisibleTo(page));
            QVERIFY(!list->isVisibleTo(page));
        }
    }

    void library_with_violet_theme() {
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        const auto database_path = profile.filePath("foradeck.db");
        {
            Database database(database_path);
            app_record record;
            record.name = "Studio";
            record.path = QCoreApplication::applicationFilePath();
            record.tags = {"design", "work"};
            record.favorite = true;
            const auto id = database.save_application(record);
            database.record_launch(id);
            database.record_launch(id);
            record.name = "Archive";
            record.path = profile.filePath("Archive.exe");
            record.favorite = false;
            record.tags.clear();
            database.save_application(record);
        }
        const QDir root(profile.path());
        QVERIFY(root.mkpath("addons/violet"));
        const QDir target(root.filePath("addons/violet"));
        const QDir source(QString::fromUtf8(SAMPLE_JS_DIR) + "/../javascript-violet-theme");
        for (const auto *name : {"manifest.json", "main.js"})
            QVERIFY(QFile::copy(source.filePath(name), target.filePath(name)));
        const auto package = foradeck::read_plugin_package(target.filePath("manifest.json"));
        QVERIFY2(package.error.isEmpty(), qPrintable(package.error));
        QSettings approvals(profile.filePath("plugin-authorizations.ini"), QSettings::IniFormat);
        const auto prefix = "packages/" + package.id + "/";
        approvals.setValue(prefix + "digest", package.digest.toHex());
        approvals.setValue(prefix + "enabled", true);
        approvals.sync();
        QSettings settings(profile.filePath("settings.ini"), QSettings::IniFormat);
        settings.setValue("onboarding/completed", false);
        settings.sync();

        DesktopService service(nullptr, profile.path(), database_path);
        service.settings.setValue("appearance/animations", false);
        service.settings.setValue("appearance/theme", qEnvironmentVariable("FORADECK_TEST_THEME", "dark"));
        service.settings.setValue("appearance/text_scale", qEnvironmentVariable("FORADECK_TEST_SCALE", "100").toInt());
        service.settings.setValue("shortcuts/global", "");
        service.settings.setValue("shortcuts/overlay", "");
        MainWindow window(service);
        window.resize(1520, 850);
        window.show();
        auto *presentation = service.findChild<PluginPresentation *>();
        auto *view = window.findChild<QTreeView *>("application_list");
        auto *cards = window.findChild<QListView *>("application_cards");
        auto *sort = window.findChild<QComboBox *>("library_sort");
        auto *star = window.findChild<QPushButton *>("favorites_first");
        auto *actions = window.findChild<QPushButton *>("library_actions");
        auto *path = window.findChild<QTextEdit *>("inspector_application_path");
        auto *count = window.findChild<QLabel *>("inspector_launch_count");
        auto *last = window.findChild<QLabel *>("inspector_last_launch");
        QVERIFY(presentation && view && cards && sort && star && actions && actions->menu() && path && count && last);
        QTRY_COMPARE(view->model()->rowCount(), 2);
        const auto first = [&] { return view->model()->index(0, 0); };
        QCOMPARE(first().data().toString(), QStringLiteral("Archive"));
        view->setCurrentIndex(first());
        QTRY_COMPARE(count->text(), QStringLiteral("0"));
        QCOMPARE(last->text(), QStringLiteral("Never"));
        star->click();
        QCOMPARE(sort->currentIndex(), 2);
        QCOMPARE(service.settings.value("library/sort").toInt(), 2);
        QCOMPARE(first().data().toString(), QStringLiteral("Studio"));
        view->setCurrentIndex(first());
        QTRY_COMPARE(count->text(), QStringLiteral("2"));
        QVERIFY(last->text() != "Never");
        const auto native_path = QDir::toNativeSeparators(QCoreApplication::applicationFilePath());
        QCOMPARE(path->toolTip(), native_path);
        if (QGuiApplication::platformName() == "offscreen") {
            path->selectAll();
            path->copy();
            QCOMPARE(QApplication::clipboard()->text(), native_path);
            path->moveCursor(QTextCursor::Start);
        }
        const auto capture = [&](const QString &file) {
            const auto directory = qEnvironmentVariable("FORADECK_TEST_CAPTURES");
            if (!directory.isEmpty())
                QVERIFY(window.grab().save(QDir(directory).filePath(file)));
        };
        QCoreApplication::processEvents();
        capture("library.png");
        if (!can_run_javascript())
            QSKIP("This environment cannot create the required bubblewrap namespaces");
        QTRY_VERIFY(presentation->themes().contains(package.id));
        service.settings.setValue("appearance/plugin_theme", package.id);
        emit service.appearance_changed();
        QTRY_COMPARE(presentation->favorite_color(), QColor("#f0c48b"));
        QTRY_VERIFY(path->isVisible());
        QCoreApplication::processEvents();
        capture("library-violet.png");
        auto *copy = window.findChild<QPushButton *>("inspector_copy_path");
        auto *hint = window.findChild<QLabel *>("inspector_copy_path_hint");
        auto *action = window.findChild<QAction *>("copy_path");
        QVERIFY(copy && copy->isEnabled() && hint && action);
        action->setShortcut(QKeySequence("Ctrl+Shift+P"));
        QCOMPARE(hint->text(), action->shortcut().toString(QKeySequence::NativeText));
        action->setShortcut({});
        QVERIFY(hint->isHidden());
        auto *location = window.findChild<QFrame *>("inspector_location");
        QVERIFY(location);
        QCOMPARE(location->grab().toImage().pixelColor(12, 3), QColor("#15111d"));
        auto *cards_action = actions->menu()->findChild<QAction *>("library_cards");
        QVERIFY(cards_action);
        cards_action->trigger();
        QTRY_VERIFY(cards->isVisible());
        QCOMPARE(cards->currentIndex().data().toString(), QStringLiteral("Studio"));
        star->click();
        QCOMPARE(sort->currentIndex(), 0);
        QCOMPARE(first().data().toString(), QStringLiteral("Archive"));
        QCOMPARE(cards->currentIndex().data().toString(), QStringLiteral("Studio"));
        service.clear_history();
        QTRY_COMPARE(count->text(), QStringLiteral("0"));
        QCOMPARE(last->text(), QStringLiteral("Never"));
    }

    void enables_and_disables_the_sample_from_the_sidebar() {
        if (!can_run_javascript())
            QSKIP("This environment cannot create the required bubblewrap namespaces");
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        const QDir root(profile.path());
        QVERIFY(root.mkpath("addons/sample"));
        const QDir target(root.filePath("addons/sample"));
        const QDir source(QString::fromUtf8(SAMPLE_JS_DIR));
        for (const auto *name : {"manifest.json", "main.js"})
            QVERIFY(QFile::copy(source.filePath(name), target.filePath(name)));
        QFile script(target.filePath("main.js"));
        QVERIFY(script.open(QIODevice::Append));
        const QByteArray theme_script = R"(
foradeck.ui.themes.publish({icons: {color: "#303070"}, palette: {
    background: "#ffffff", surface: "#eeeeee", text: "#111111", accent: "#303070", accentText: "#ffffff"
}});
)";
        QCOMPARE(script.write(theme_script), theme_script.size());
        script.close();
        const auto packages = foradeck::scan_plugin_packages(profile.path());
        QCOMPARE(packages.size(), 1);
        const auto &package = packages.front();
        QVERIFY2(package.error.isEmpty(), qPrintable(package.error));

        QSettings approvals(profile.filePath("plugin-authorizations.ini"), QSettings::IniFormat);
        const auto prefix = "packages/" + package.id + "/";
        approvals.setValue(prefix + "digest", package.digest.toHex());
        approvals.setValue(prefix + "grants", QStringList{"workspaces.read"});
        approvals.setValue("appearance/theme", "unavailable");
        approvals.sync();
        QCOMPARE(approvals.status(), QSettings::NoError);
        {
            Database database(profile.filePath("foradeck.db"));
            workspace_record workspace;
            workspace.name =
                QStringLiteral("JavaScript fixture workspace \U0001f469\u200d\U0001f4bb\U0001bca0\U0001bca3");
            workspace_item item;
            item.kind = workspace_item_kind::url;
            item.target = "https://example.invalid/";
            workspace.items.append(item);
            database.save_workspace(workspace);
        }

        DesktopService service(nullptr, profile.path(), profile.filePath("foradeck.db"));
        MainWindow window(service);
        auto *page = window.findChild<QWidget *>("plugins_page");
        QVERIFY(page);
        service.settings.setValue("onboarding/completed", true);
        window.start();
        service.navigate("plugins");
        QTRY_VERIFY(service.is_ready());

        const auto enable_control = [page]() -> QCheckBox * {
            for (auto *control : page->findChildren<QCheckBox *>())
                if (control->text() == "Enabled")
                    return control;
            return nullptr;
        };
        const auto shows_workspace = [page] {
            for (const auto *label : page->findChildren<QLabel *>())
                if (label->text() == QStringLiteral("JavaScript fixture workspace \U0001f469\U0001f4bb"))
                    return true;
            return false;
        };
        QVERIFY(enable_control());
        QVERIFY(!shows_workspace());
        enable_control()->setChecked(true);
        QTRY_VERIFY(shows_workspace());
        QCOMPARE(service.catalog().workspaces.first().name,
                 QStringLiteral("JavaScript fixture workspace \U0001f469\u200d\U0001f4bb\U0001bca0\U0001bca3"));
        auto *settings_action = window.findChild<QAction *>("settings");
        auto *presentation = service.findChild<PluginPresentation *>();
        QVERIFY(settings_action && presentation);
        const auto theme_id = "plugin:" + package.id;
        for (const auto &id : {theme_id, QStringLiteral("light")}) {
            settings_action->trigger();
            auto *settings = window.findChild<QDialog *>("settings");
            QVERIFY(settings);
            auto *appearance = settings->findChild<QPushButton *>("settings_appearance_category");
            QVERIFY(appearance);
            appearance->click();
            auto *theme = settings->findChild<QComboBox *>("appearance_theme");
            auto *buttons = settings->findChild<QDialogButtonBox *>(QString{}, Qt::FindDirectChildrenOnly);
            QVERIFY(theme && buttons);
            QTRY_VERIFY(theme->findData(theme_id) >= 0);
            QCOMPARE(theme->itemText(theme->findData(theme_id)), package.name);
            QCOMPARE(theme->currentData().toString(), id == "light" ? theme_id : QStringLiteral("plugin:unavailable"));
            theme->setCurrentIndex(theme->findData(id));
            buttons->button(QDialogButtonBox::Save)->click();
            QTRY_VERIFY(!window.findChild<QDialog *>("settings"));
            QCOMPARE(service.settings.value("appearance/plugin_theme").toString(),
                     id == theme_id ? package.id : QString{});
            QCOMPARE(presentation->image_theme().value("icons").toObject().isEmpty(), id != theme_id);
            approvals.sync();
            QVERIFY(!approvals.contains("appearance/theme"));
        }
        QCOMPARE(service.settings.value("appearance/theme").toString(), QStringLiteral("light"));

        QVERIFY(enable_control());
        enable_control()->setChecked(false);
        QTRY_VERIFY(!shows_workspace());
    }
};

QTEST_MAIN(PluginJavaScriptTest)
#include "plugin_javascript_test.moc"
