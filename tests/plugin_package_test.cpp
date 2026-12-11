#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include "PluginPackage.h"

namespace {
bool write_file(const QString &path, const QByteArray &bytes) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}
}

class PluginPackageTest : public QObject {
    Q_OBJECT
private slots:
    void reads_localized_plugin_and_theme_names() {
        QTemporaryDir profile;
        const auto path = profile.filePath("manifest.json");
        QVERIFY(write_file(profile.filePath("main.js"), "/* theme */"));
        QVERIFY(write_file(path, R"({"id":"example","name":"Example","name_ru":"Пример",
            "theme_name":"Twilight","theme_name_ru":"Сумерки","version":"1.0","api_version":1,"kind":"js"})"));
        const auto package = foradeck::read_plugin_package(path);
        QVERIFY2(package.error.isEmpty(), qPrintable(package.error));
        QCOMPARE(package.display_name("en"), QStringLiteral("Example"));
        QCOMPARE(package.display_name("ru"), QStringLiteral("Пример"));
        QCOMPARE(package.theme_display_name("en"), QStringLiteral("Twilight"));
        QCOMPARE(package.theme_display_name("ru"), QStringLiteral("Сумерки"));

        QVERIFY(write_file(path, R"({"id":"example","name":"Example","version":"1.0","api_version":1,"kind":"js"})"));
        const auto legacy = foradeck::read_plugin_package(path);
        QVERIFY(legacy.error.isEmpty());
        QCOMPARE(legacy.display_name("ru"), QStringLiteral("Example"));
        QCOMPARE(legacy.theme_display_name("ru"), QStringLiteral("Example"));
    }

    void accepts_only_declared_entry_bytes() {
        QTemporaryDir profile;
        const QDir root(profile.path());
        QVERIFY(root.mkpath("addons/example"));
        const auto directory = root.filePath("addons/example/");
        QVERIFY(write_file(directory + "manifest.json",
                           R"({"id":"example","name":"Example","version":"1.0","api_version":1,"kind":"js"})"));
        QVERIFY(write_file(directory + "main.js", "/* approved */"));

        const auto packages = foradeck::scan_plugin_packages(profile.path());
        QCOMPARE(packages.size(), 1);
        QVERIFY(packages.front().error.isEmpty());
        QCOMPARE(foradeck::verified_plugin_entry(packages.front()), QByteArray("/* approved */"));

        QVERIFY(write_file(directory + "main.js", "/* replaced */"));
        QVERIFY(foradeck::verified_plugin_entry(packages.front()).isNull());
    }

    void rejects_incompatible_native_abi_before_reading_entry() {
        QTemporaryDir profile;
        const auto path = QDir(profile.path()).filePath("manifest.json");
        QVERIFY(write_file(
            path, R"({"id":"example","name":"Example","version":"1.0","api_version":1,"kind":"cpp","abi":"wrong"})"));
        const auto package = foradeck::read_plugin_package(path);
        QCOMPARE(package.kind, foradeck::plugin_kind::native);
        QVERIFY(package.error.contains("ABI"));
        QVERIFY(package.digest.isEmpty());
    }

    void duplicate_package_ids_are_rejected() {
        QTemporaryDir profile;
        const QDir root(profile.path());
        for (const auto &folder : {QStringLiteral("first"), QStringLiteral("second")}) {
            QVERIFY(root.mkpath("addons/" + folder));
            const auto directory = root.filePath("addons/" + folder + '/');
            const auto api = folder == "first" ? "2" : "1";
            QVERIFY(write_file(directory + "manifest.json",
                               QByteArray(R"({"id":"duplicate","name":"Example","version":"1.0","api_version":)") +
                                   api + R"(,"kind":"js"})"));
            QVERIFY(write_file(directory + "main.js", "/* example */"));
        }
        const auto packages = foradeck::scan_plugin_packages(profile.path());
        QCOMPARE(packages.size(), 2);
        for (const auto &package : packages)
            QVERIFY(!package.error.isEmpty());
    }

    void rejects_non_utf8_scripts() {
        QTemporaryDir profile;
        const QDir root(profile.path());
        QVERIFY(root.mkpath("addons/example"));
        const auto directory = root.filePath("addons/example/");
        QVERIFY(write_file(directory + "manifest.json",
                           R"({"id":"example","name":"Example","version":"1.0","api_version":1,"kind":"js"})"));
        QVERIFY(write_file(directory + "main.js", QByteArray::fromHex("c328")));
        const auto packages = foradeck::scan_plugin_packages(profile.path());
        QCOMPARE(packages.size(), 1);
        QVERIFY(!packages.front().error.isEmpty());
    }
};

QTEST_GUILESS_MAIN(PluginPackageTest)
#include "plugin_package_test.moc"
