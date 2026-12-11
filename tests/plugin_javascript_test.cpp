#include <QAction>
#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QLabel>
#include <QListWidget>
#include <QProcess>
#include <QPushButton>
#include <QScopeGuard>
#include <QTabBar>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

#include "Database.h"
#include "DesktopService.h"
#include "MainWindow.h"
#include "PluginPackage.h"
#include "PluginPresentation.h"

class PluginJavaScriptTest : public QObject {
    Q_OBJECT
private slots:
    void permission_presets_and_manual_changes_are_staged_until_saved() {
        QTemporaryDir profile;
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
        QVERIFY(page);
        QVERIFY(!page->findChild<QCheckBox *>("catalog.applications.remove"));
        for (const bool save : {false, true}) {
            auto *edit = page->findChild<QPushButton *>("edit_plugin_permissions");
            QVERIFY(edit);
            QTimer::singleShot(0, page, [&] {
                auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                if (!dialog)
                    return;
                auto reject = qScopeGuard([dialog] { dialog->reject(); });
                QCOMPARE(dialog->objectName(), QStringLiteral("plugin_permissions"));
                QVERIFY(dialog->property("foradeckPluginProtected").toBool());
                auto *preset = dialog->findChild<QComboBox *>("permission_preset");
                auto *tabs = dialog->findChild<QTabBar *>();
                auto *remove = dialog->findChild<QCheckBox *>("catalog.applications.remove");
                auto *read = dialog->findChild<QCheckBox *>("catalog.applications.read");
                QVERIFY(preset && tabs && remove && read);
                QCOMPARE(preset->currentIndex(), 0);
                preset->setCurrentIndex(1);
                emit preset->activated(1);
                tabs->setCurrentIndex(1);
                QVERIFY(read->isChecked());
                QVERIFY(!remove->isChecked());
                remove->setChecked(true);
                QCOMPARE(preset->currentIndex(), -1);
                approvals.sync();
                QVERIFY(approvals.value(prefix + "grants").toStringList().isEmpty());
                if (save)
                    dialog->accept();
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

    void remembers_external_manifest_when_reopening_profile() {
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

    void enables_and_disables_the_sample_from_the_sidebar() {
#ifdef Q_OS_LINUX
        QProcess probe;
        probe.start("/usr/bin/bwrap", {"--unshare-all", "--unshare-user", "--disable-userns", "--as-pid-1", "--uid",
                                       "65534", "--gid", "65534", "--ro-bind", "/", "/", "--", "/usr/bin/true"});
        if (!probe.waitForFinished(3000) || probe.exitStatus() != QProcess::NormalExit || probe.exitCode() != 0)
            QSKIP("This environment cannot create the required bubblewrap namespaces");
#endif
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
            workspace.name = "JavaScript fixture workspace";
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
                if (label->text() == "JavaScript fixture workspace")
                    return true;
            return false;
        };
        QVERIFY(enable_control());
        QVERIFY(!shows_workspace());
        enable_control()->setChecked(true);
        QTRY_VERIFY(shows_workspace());
        auto *settings_action = window.findChild<QAction *>("settings");
        auto *presentation = service.findChild<PluginPresentation *>();
        QVERIFY(settings_action && presentation);
        const auto theme_id = "plugin:" + package.id;
        for (const auto &id : {theme_id, QStringLiteral("light")}) {
            settings_action->trigger();
            auto *settings = window.findChild<QDialog *>("settings");
            QVERIFY(settings);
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
