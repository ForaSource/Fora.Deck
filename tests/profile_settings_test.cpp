#include <limits>
#include <QDataStream>
#include <QKeySequence>
#include <QSettings>
#include <QTemporaryDir>
#include <QtTest>

#include "Database.h"
#include "ProfileBackup.h"
#include "ProfileSettings.h"

class ProfileSettingsTest : public QObject {
    Q_OBJECT
private slots:
    void failed_change_restores_missing_and_existing_keys_and_can_retry() {
        static bool writable = true;
        static int attempts = 0;
        const auto format = QSettings::registerFormat(
            "fixture",
            [](QIODevice &device, QSettings::SettingsMap &data) {
                QDataStream stream(&device);
                stream >> data;
                return stream.status() == QDataStream::Ok;
            },
            [](QIODevice &device, const QSettings::SettingsMap &data) {
                ++attempts;
                if (!writable)
                    return false;
                QDataStream stream(&device);
                stream << data;
                return stream.status() == QDataStream::Ok;
            });
        QVERIFY(format != QSettings::InvalidFormat);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath("profile.fixture");
        const auto confirmation = QStringLiteral("sources/confirm_removal");
        const auto startup = QStringLiteral("behavior/startup");
        {
            QSettings settings(path, format);
            QVERIFY(profile_settings::apply_changes(settings, {{startup, "show"}}));
            writable = false;
            attempts = 0;
            QVERIFY(!profile_settings::apply_changes(settings, {{startup, "tray"}, {confirmation, false}}));
            QVERIFY(attempts >= 2);
            QVERIFY(!settings.contains(confirmation));
            QVERIFY(settings.value(confirmation, true).toBool());
            QCOMPARE(settings.value(startup).toString(), QString("show"));
            writable = true;
            QVERIFY(profile_settings::apply_changes(settings, {{startup, "tray"}}));
        }
        QSettings reopened(path, format);
        QCOMPARE(reopened.value(startup).toString(), QString("tray"));
        QVERIFY(!reopened.contains(confirmation));
        QVERIFY(reopened.value(confirmation, true).toBool());
    }

    void typed_values_data() {
        QTest::addColumn<QVariant>("value");
        QTest::newRow("window-geometry") << QVariant(QByteArray("abc\0xyz", 7));
        QTest::newRow("signed-limit") << QVariant::fromValue(std::numeric_limits<qint64>::min());
        QTest::newRow("unsigned-limit") << QVariant::fromValue(std::numeric_limits<quint64>::max());
        QTest::newRow("window-position") << QVariant(QRect(-1900, 20, 1120, 700));
        QTest::newRow("shortcut") << QVariant::fromValue(QKeySequence("Ctrl+Alt+Space", QKeySequence::PortableText));
        QTest::newRow("empty-path-list") << QVariant(QStringList{});
        QTest::newRow("file-metadata") << QVariant(
            QVariantMap{{"report.pdf", QVariantMap{{"tags", QStringList{"work", "draft"}}, {"favorite", true}}}});
    }

    void typed_values() {
        QFETCH(QVariant, value);
        const auto decoded = profile_settings::decode(profile_settings::encode(value));
        QCOMPARE(decoded.metaType().id(), value.metaType().id());
        QCOMPARE(decoded, value);
    }

    void malformed_setting_data() {
        QTest::addColumn<QByteArray>("encoded");
        QTest::newRow("unknown-type") << QByteArray(R"({"type":"unknown","value":"text"})");
        QTest::newRow("invalid-binary") << QByteArray(R"({"type":"QByteArray","value":"**"})");
        QTest::newRow("out-of-range-int") << QByteArray(R"({"type":"int","value":"2147483648"})");
        QTest::newRow("negative-unsigned") << QByteArray(R"({"type":"uint","value":"-1"})");
        QTest::newRow("list-element-type") << QByteArray(R"({"type":"QStringList","value":["work",42]})");
        QTest::newRow("incomplete-map-entry") << QByteArray(R"({"type":"QVariantMap","value":{"x":{}}})");
    }

    void malformed_setting() {
        QFETCH(QByteArray, encoded);
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, profile_settings::decode(encoded));
    }

    void transfer_rejects_local_capabilities() {
        for (const auto *key : {"ai/enabled", "AI/openai/credential", "automation/login", "Automation/approval",
                                "content/enabled", "Content/roots", "Archive/reference", "observations/enabled",
                                "organizer/years/key", "storage/volumes", "discovery/folders", "Discovery/deferred"}) {
            const profile_settings::values injected{{key, true}};
            QVERIFY_THROWS_EXCEPTION(std::runtime_error, profile_settings::validate_keys(injected));
        }
    }

    void restore_keeps_local_token_state_data() {
        QTest::addColumn<bool>("local_marker");
        QTest::newRow("destination-with-token") << true;
        QTest::newRow("destination-without-token") << false;
    }

    void restore_keeps_local_token_state() {
        QFETCH(bool, local_marker);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto db_path = directory.filePath("profile.db");
        const auto ini_path = directory.filePath("profile.ini");
        const auto backup_path = directory.filePath("transfer.foradeckprofile");
        { Database empty_profile(db_path); }
        QCoreApplication::setApplicationVersion("1.0.0");
        const QByteArray geometry("window\0position", 15);
        {
            QSettings source(ini_path, QSettings::IniFormat);
            source.setValue("window/geometry", geometry);
            source.setValue("ai/enabled", true);
            source.setValue("ai/permissions", QStringList{"apps.edit"});
            source.setValue("automation/login", "42");
            source.setValue("files/mode", "basic");
            source.setValue("files/roots", QStringList{directory.path()});
            source.setValue("content/enabled", true);
            source.setValue("content/roots", QStringList{directory.path()});
            source.setValue(profile_settings::token_marker, !local_marker);
            source.sync();
            QCOMPARE(source.status(), QSettings::NoError);
        }
        ProfileBackup::create(backup_path, db_path, ini_path);
        const auto preview = ProfileBackup::inspect(backup_path);
        QCOMPARE(preview.counts.value("settings"), 3);
        {
            QSettings destination(ini_path, QSettings::IniFormat);
            destination.clear();
            destination.setValue("local/only", "previous value");
            destination.setValue("content/roots", QStringList{"previous"});
            destination.setValue(profile_settings::token_marker, local_marker);
            destination.sync();
            QCOMPARE(destination.status(), QSettings::NoError);
        }
        const QDir recovery(ProfileBackup::restore(backup_path, db_path, ini_path, preview.fingerprint));
        QSettings restored(ini_path, QSettings::IniFormat);
        QCOMPARE(restored.value("window/geometry").toByteArray(), geometry);
        QVERIFY(!restored.contains("ai/enabled"));
        QVERIFY(!restored.contains("ai/permissions"));
        QVERIFY(!restored.contains("automation/login"));
        QCOMPARE(restored.value("files/mode").toString(), "off");
        QCOMPARE(restored.value("files/roots").toStringList(), QStringList{directory.path()});
        QVERIFY(!restored.contains("content/enabled"));
        QVERIFY(!restored.contains("content/roots"));
        QCOMPARE(restored.value(profile_settings::token_marker).toBool(), local_marker);
        QVERIFY(!restored.contains("local/only"));
        QSettings previous(recovery.filePath("settings.ini"), QSettings::IniFormat);
        QCOMPARE(previous.value("local/only").toString(), QString("previous value"));
        QCOMPARE(ProfileBackup::inspect(recovery.filePath("previous.foradeckprofile")).counts.value("settings"), 1);
    }
};

QTEST_GUILESS_MAIN(ProfileSettingsTest)
#include "profile_settings_test.moc"
