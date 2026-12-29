#include <limits>
#include <QDataStream>
#include <QKeySequence>
#include <QSettings>
#include <QTemporaryDir>
#include <QtTest>

#include "Database.h"
#include "MetadataService.h"
#include "ProfileBackup.h"
#include "ProfileSettings.h"

class ProfileSettingsTest : public QObject {
    Q_OBJECT
private slots:
    void service_offers_follow_user_actions_and_profile() {
        using namespace metadata_service;
        for (const auto first : {entry::search, entry::drives}) {
            const auto other = first == entry::search ? entry::drives : entry::search;
            offer_queue queue;
            preferences saved;
            // Neither tray startup nor restoring the last section is an explicit action.
            QVERIFY(!queue.request(saved, first, false));
            QVERIFY(queue.request(saved, first, true));
            QVERIFY(!queue.request(saved, first, true));
            saved = queue.resolve(saved, false);
            offer_queue restarted;
            QVERIFY(!restarted.request(saved, first, true));
            QVERIFY(restarted.request(saved, other, true));
            saved = restarted.resolve(saved, false);
            QCOMPARE(saved.seen, 3u);
            preferences second_profile;
            QVERIFY(queue.request(second_profile, first, true));
            QVERIFY(!queue.request(second_profile, other, true));
            QCOMPARE(queue.resolve(second_profile, false).seen, 3u);
            QVERIFY(queue.request(second_profile, first, true));
            second_profile = queue.resolve(second_profile, true);
            QVERIFY(!queue.request(second_profile, other, true));
        }
    }

    void service_management_rechecks_permissions_and_transport() {
        using namespace metadata_service;
        availability probe{state::absent, true};
        int elevations = 0;
        int starts = 0;
        auto inspect = [&](bool start) {
            starts += start;
            return probe;
        };
        auto cancel = [&](action) {
            ++elevations;
            return outcome::cancelled;
        };
        QCOMPARE(manage(action::install, inspect, cancel).operation, outcome::cancelled);
        QCOMPARE(elevations, 1);
        QCOMPARE(starts, 0);
        for (const auto installed : {state::stopped, state::incompatible, state::unavailable, state::ready}) {
            probe.current = installed;
            QVERIFY(!offer(probe));
            QCOMPARE(manage(action::install, inspect, cancel).operation, outcome::failed);
        }
        probe = {state::absent, false};
        QCOMPARE(manage(action::install, inspect, cancel).operation, outcome::failed);
        QCOMPARE(manage(action::remove, inspect, cancel).operation, outcome::failed);
        QCOMPARE(elevations, 1);
        probe.verified_package = true;
        const auto installed = manage(action::install, inspect, [&](action) {
            probe = {state::unavailable, true, true};
            return outcome::success;
        });
        QCOMPARE(installed.operation, outcome::failed);
        QCOMPARE(starts, 1);
        probe = {state::incompatible, true, true, true};
        QCOMPARE(manage(action::update, inspect,
                        [&](action) {
                            probe = {state::ready, true, true, false, true};
                            return outcome::success;
                        })
                     .operation,
                 outcome::success);
        QCOMPARE(starts, 2);
        QCOMPARE(manage(action::remove, inspect,
                        [&](action) {
                            probe = {state::absent, true};
                            return outcome::success;
                        })
                     .operation,
                 outcome::success);
        QCOMPARE(starts, 2);
    }

    void service_client_does_not_elevate_after_another_profile_installs() {
        using namespace metadata_service;
        const availability before{state::absent, true};
        QVERIFY(offer(before));
        const availability shared{state::ready, true, true};
        int requests = 0;
        const auto result = manage(
            action::install, [&](bool) { return shared; },
            [&](action) {
                ++requests;
                return outcome::success;
            });
        QCOMPARE(requests, 0);
        QCOMPARE(result.after.current, state::ready);
        QVERIFY(!allowed(action::update, shared));
        QVERIFY(allowed(action::remove, shared));
        const availability incompatible{state::incompatible, true, true, true};
        QVERIFY(allowed(action::update, incompatible));
        QVERIFY(!allowed(action::install, incompatible));
    }

    void service_management_requires_verified_registration_after_changes() {
        using namespace metadata_service;
        availability machine{state::absent, true, true};
        QVERIFY(!offer(machine));
        QVERIFY(allowed(action::remove, machine));
        const auto inspect = [&](bool) { return machine; };
        const auto unchanged = [](action) { return outcome::success; };
        QCOMPARE(manage(action::remove, inspect, unchanged).operation, outcome::failed);
        machine = {state::ready, true, true, true};
        QCOMPARE(manage(action::update, inspect, unchanged).operation, outcome::failed);
        machine = {state::absent, true};
        const auto no_registration = manage(action::install, inspect, [&](action) {
            machine = {state::ready, true};
            return outcome::success;
        });
        QCOMPARE(no_registration.operation, outcome::failed);
        machine = {state::absent, true};
        bool attempted_start = false;
        const auto deferred = manage(
            action::install,
            [&](bool start) {
                attempted_start |= start;
                return machine;
            },
            [](action) { return outcome::restart_required; });
        QCOMPARE(deferred.operation, outcome::restart_required);
        QVERIFY(!attempted_start);
    }

    void service_protocol_fails_closed() {
        using namespace service_protocol;
        using metadata_service::handshake;
        using metadata_service::state;
        Writer reply;
        reply.header(static_cast<std::uint32_t>(status::ready));
        reply.number(metadata | journal);
        auto bytes = reply.buffer();
        QCOMPARE(handshake(bytes), state::ready);
        bytes[12] = metadata;
        QCOMPARE(handshake(bytes), state::incompatible);
        bytes[4] = version + 1;
        QCOMPARE(handshake(bytes), state::incompatible);
        bytes[4] = version;
        bytes.resize(13);
        QCOMPARE(handshake(bytes), state::unavailable);
        Writer rejected;
        rejected.header(static_cast<std::uint32_t>(status::denied));
        QCOMPARE(handshake(rejected.buffer()), state::unavailable);
        QCOMPARE(handshake({}), state::incompatible);
        auto trailing = reply.buffer();
        trailing.push_back(1);
        QCOMPARE(handshake(trailing), state::unavailable);
        Writer malformed;
        malformed.number(frame_limit + 1);
        Reader input(malformed.buffer());
        QVERIFY(input.binary(frame_limit).empty());
        QVERIFY(!input.good());
    }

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
        for (const auto *key :
             {"ai/enabled", "AI/openai/credential", "automation/login", "Automation/approval", "content/enabled",
              "Content/roots", "Archive/reference", "observations/enabled", "organizer/years/key", "storage/volumes",
              "discovery/folders", "Discovery/deferred", "service/offers", "Service/disabled"}) {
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
