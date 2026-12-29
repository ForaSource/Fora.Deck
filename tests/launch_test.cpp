#include <algorithm>
#include <QFuture>
#include <QJsonArray>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QScopeGuard>
#include <QtConcurrent/QtConcurrentRun>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>
#include <QUuid>

#include "browser_session_fixture.h"
#include "BrowserSession.h"
#include "LaunchArguments.h"
#include "Manager.h"

#ifdef Q_OS_WIN
#include <windows.h>
#include <shellapi.h>
#endif

class LaunchTest : public QObject {
    Q_OBJECT
private slots:
    void startup_restart_keeps_only_persistent_options() {
        using namespace foradeck;
        const auto launch = startup_request({"--background", "--launch-id", "9007199254740993", "--safe-mode"});
        QVERIFY(launch);
        QCOMPARE(launch->value("command").toString(), QString("launch"));
        QCOMPARE(launch->value("id").toString(), QString("9007199254740993"));
        const auto scenario = startup_request({"--scenario-id", "12"});
        QVERIFY(scenario);
        QCOMPARE(scenario->value("command").toString(), QString("scenario"));
        QVERIFY(!startup_request({"--launch-id", "1", "--scenario-id", "2"}));
        QVERIFY(!startup_request({"--launch-id", "1", "--launch-id", "2"}));
        QVERIFY(!startup_request({"--scenario-id", "0"}));
        QVERIFY(!startup_request({"--overlay", "--scenario-id", "2"}));
        for (const auto &option : {"--launch-id", "--scenario-id"}) {
            const auto restarted = restart_arguments(
                {"--background", option, "12", "--safe-mode", "--overlay", "--wait-for-profile", "--check-startup"});
            QCOMPARE(restarted, (QStringList{"--background", "--safe-mode", "--wait-for-profile"}));
            const auto next = startup_request(restarted);
            QVERIFY(next);
            QCOMPARE(next->value("command").toString(), QString("show"));
            QVERIFY(!next->contains("id"));
        }
    }

    void startup_channel_acknowledges_only_queued_commands() {
        using namespace foradeck;
        const auto name = "foradeck-test-" + QUuid::createUuid().toString(QUuid::Id128);
        QLocalServer server;
        QList<QJsonObject> queued;
        accept_startup_requests(server, server, [&](QJsonObject request) { queued.append(std::move(request)); });
        auto forward = [name](QJsonObject request) {
            return QtConcurrent::run([name, request] { return forward_startup_request(name, request, 1500); });
        };
        auto early = forward(*startup_request({"--launch-id", "12"}));
        QTest::qWait(75);
        QVERIFY(!early.isFinished());
        QVERIFY(server.listen(name));
        QTRY_VERIFY(early.isFinished());
        QCOMPARE(early.result(), startup_delivery::queued);
        QCOMPARE(queued.size(), 1);
        QCOMPARE(queued.front().value("id").toString(), QString("12"));

        auto invalid = forward(QJsonObject{{"command", "scenario"}, {"id", "0"}});
        QTRY_VERIFY(invalid.isFinished());
        QCOMPARE(invalid.result(), startup_delivery::rejected);
        QCOMPARE(queued.size(), 1);
    }

    void startup_channel_requires_confirmation() {
        using namespace foradeck;
        const auto name = "foradeck-test-" + QUuid::createUuid().toString(QUuid::Id128);
        QLocalServer server;
        bool disconnected = false;
        QVERIFY(server.listen(name));
        connect(&server, &QLocalServer::newConnection, &server, [&] {
            auto *socket = server.nextPendingConnection();
            const auto drop = [&disconnected, socket] {
                disconnected = true;
                socket->disconnectFromServer();
            };
            connect(socket, &QLocalSocket::readyRead, &server, drop);
            if (socket->bytesAvailable())
                drop();
        });
        auto request =
            QtConcurrent::run([name] { return forward_startup_request(name, *startup_request({"--overlay"}), 1200); });
        QTRY_VERIFY(request.isFinished());
        QVERIFY(disconnected);
        QCOMPARE(request.result(), startup_delivery::unconfirmed);
    }

    void startup_channel_rejects_full_unterminated_acknowledgement() {
        using namespace foradeck;
        const auto name = "foradeck-test-" + QUuid::createUuid().toString(QUuid::Id128);
        QLocalServer server;
        QVERIFY(server.listen(name));
        int connection_count = 0;
        bool replied = false;
        connect(&server, &QLocalServer::newConnection, &server, [&] {
            ++connection_count;
            auto *socket = server.nextPendingConnection();
            const auto reply = [&replied, socket] {
                if (!socket->canReadLine())
                    return;
                socket->readLine();
                replied = socket->write(QByteArray(32, 'x')) == 32;
            };
            connect(socket, &QLocalSocket::readyRead, &server, reply);
            reply();
        });
        auto request =
            QtConcurrent::run([name] { return forward_startup_request(name, *startup_request({"--overlay"}), 5000); });
        QTRY_VERIFY_WITH_TIMEOUT(replied, 2000);
        QTRY_VERIFY_WITH_TIMEOUT(request.isFinished(), 1000);
        QCOMPARE(request.result(), startup_delivery::unconfirmed);
        QCOMPARE(connection_count, 1);
    }

    void startup_channel_waits_for_complete_frame() {
        using namespace foradeck;
        const auto name = "foradeck-test-" + QUuid::createUuid().toString(QUuid::Id128);
        QLocalServer server;
        QList<QJsonObject> queued;
        accept_startup_requests(server, server, [&](QJsonObject request) { queued.append(std::move(request)); });
        QVERIFY(server.listen(name));

        QLocalSocket client;
        client.connectToServer(name);
        QTRY_COMPARE(client.state(), QLocalSocket::ConnectedState);
        const QByteArray first = R"({"command":"launch","id":)";
        QCOMPARE(client.write(first), first.size());
        QTRY_VERIFY(server.findChild<QLocalSocket *>());
        auto *peer = server.findChild<QLocalSocket *>();
        QTRY_COMPARE(peer->bytesAvailable(), first.size());
        QVERIFY(queued.isEmpty());
        QVERIFY(!client.canReadLine());

        const QByteArray last = "\"42\"}\n";
        QCOMPARE(client.write(last), last.size());
        QTRY_VERIFY(client.canReadLine());
        QCOMPARE(client.readLine(), QByteArray("queued\n"));
        QTRY_COMPARE(client.state(), QLocalSocket::UnconnectedState);
        QCOMPARE(queued.size(), 1);
        QCOMPARE(queued.front().value("id").toString(), "42");
    }

    void startup_channel_validates_frames_data() {
        QTest::addColumn<QByteArray>("frame");
        QTest::addColumn<QByteArray>("reply");
        QTest::addColumn<QString>("command");
        QTest::newRow("malformed-json") << QByteArray("{not-json}\n") << QByteArray("rejected\n") << QString{};
        QTest::newRow("oversized-request") << QByteArray(16385, ' ') << QByteArray("rejected\n") << QString{};
        QTest::newRow("legacy-show") << QByteArray("show") << QByteArray("queued\n") << QString("show");
        QTest::newRow("legacy-overlay") << QByteArray("overlay") << QByteArray("queued\n") << QString("overlay");
    }

    void startup_channel_validates_frames() {
        using namespace foradeck;
        QFETCH(QByteArray, frame);
        QFETCH(QByteArray, reply);
        QFETCH(QString, command);
        const auto name = "foradeck-test-" + QUuid::createUuid().toString(QUuid::Id128);
        QLocalServer server;
        QList<QJsonObject> queued;
        accept_startup_requests(server, server, [&](QJsonObject request) { queued.append(std::move(request)); });
        QVERIFY(server.listen(name));

        QLocalSocket client;
        client.connectToServer(name);
        QTRY_COMPARE(client.state(), QLocalSocket::ConnectedState);
        QCOMPARE(client.write(frame), frame.size());
        QTRY_VERIFY(client.canReadLine());
        QCOMPARE(client.readLine(), reply);
        QCOMPARE(queued.size(), command.isEmpty() ? 0 : 1);
        if (!command.isEmpty())
            QCOMPARE(queued.front().value("command").toString(), command);
    }

    void split_arguments_data() {
        QTest::addColumn<QByteArray>("input");
        QTest::addColumn<QByteArrayList>("expected");
        QTest::newRow("only-whitespace") << QByteArray(" \t\r\n") << QByteArrayList{};
        QTest::newRow("quoted-empty") << QByteArray("a \"\" '' b") << QByteArrayList{"a", "", "", "b"};
        QTest::newRow("mixed-quotes") << QByteArray("a'b c'\"d\" escaped\\ space")
                                      << QByteArrayList{"ab cd", "escaped space"};
        QTest::newRow("literal-unicode") << QByteArray("\"два слова\" '$HOME' *.pdf")
                                         << QByteArrayList{"два слова", "$HOME", "*.pdf"};
        QTest::newRow("backslash-in-quotes")
            << QByteArray("\"a\\qb\\\"c\" 'd\\e'") << QByteArrayList{"a\\qb\"c", "d\\e"};
        QTest::newRow("continued-line") << QByteArray("a\\\nb") << QByteArrayList{"ab"};
    }

    void split_arguments() {
        QFETCH(QByteArray, input);
        QFETCH(QByteArrayList, expected);
        QByteArrayList actual;
        for (const auto &argument : foradeck::split_launch_arguments(input.toStdString()))
            actual.append(QByteArray::fromStdString(argument));
        QCOMPARE(actual, expected);
    }

    void rejects_incomplete_arguments_data() {
        QTest::addColumn<QByteArray>("input");
        QTest::newRow("single-quote") << QByteArray("'unfinished");
        QTest::newRow("double-quote") << QByteArray("\"unfinished");
        QTest::newRow("trailing-escape") << QByteArray("unfinished\\");
        QTest::newRow("embedded-null") << QByteArray("a\0b", 3);
    }

    void rejects_incomplete_arguments() {
        QFETCH(QByteArray, input);
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument, foradeck::split_launch_arguments(input.toStdString()));
    }

    void workspace_launch_data() {
        QTest::addColumn<bool>("current_generation");
        QTest::addColumn<bool>("current_configuration");
        QTest::addColumn<bool>("platform_accepts");
        QTest::addColumn<operation_state>("expected_state");
        QTest::addColumn<operation_error_source>("expected_source");
        QTest::newRow("launched") << true << true << true << operation_state::completed << operation_error_source::none;
        QTest::newRow("cancelled") << false << true << true << operation_state::cancelled
                                   << operation_error_source::none;
        QTest::newRow("edited-after-preflight")
            << true << false << true << operation_state::error << operation_error_source::validation;
        QTest::newRow("launcher-failed") << true << true << false << operation_state::error
                                         << operation_error_source::platform;
    }

    void browser_set_launch_arguments() {
        app_record browser;
#ifdef Q_OS_WIN
        browser.path = "C:/Program Files/Browser/msedge.exe";
#else
        browser.path = "/usr/bin/microsoft-edge";
#endif
        browser.default_launch_profile = "private";
        const QStringList links{"https://example.org/b?q=one%20two", "https://example.org/a#top"};
        const auto normal = Application::with_workspace_browser_set(browser, {}, {false, links});
        QCOMPARE(normal.arguments.trimmed(), QString("--new-window \"https://example.org/b?q=one%20two\" "
                                                     "\"https://example.org/a#top\""));
        QVERIFY(normal.default_launch_profile.isEmpty());
        const auto private_set = Application::with_workspace_browser_set(browser, {}, {true, links});
        QVERIFY(private_set.arguments.trimmed().startsWith("--new-window --inprivate "));
        browser.arguments = "--profile-directory=Different";
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument,
                                 Application::with_workspace_browser_set(browser, {}, {false, links}));
        browser.arguments.clear();
#ifdef Q_OS_WIN
        browser.path = "C:/Program Files/Browser/firefox.exe";
#else
        browser.path = "/usr/bin/firefox";
#endif
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument,
                                 Application::with_workspace_browser_set(browser, {}, {true, links}));
        QCOMPARE(Application::with_workspace_browser_set(browser, {}, {true, {links.front()}}).arguments.trimmed(),
                 QString("-private-window \"https://example.org/b?q=one%20two\""));
    }

    void opera_launch_targets() {
        app_record browser;
#ifdef Q_OS_WIN
        browser.path = "C:/Program Files/Opera GX/opera.exe";
#else
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QFile launcher(directory.filePath("opera-gx.desktop"));
        QVERIFY(launcher.open(QIODevice::WriteOnly));
        const QByteArray entry = "[Desktop Entry]\nType=Application\nName=Opera GX\nExec=opera-gx %U\n";
        QCOMPARE(launcher.write(entry), entry.size());
        launcher.close();
        browser.path = launcher.fileName();
#endif
        QCOMPARE(Application::browser_family(browser), "opera-gx");
        const auto private_set = Application::with_workspace_browser_set(browser, {}, {true, {"https://example.org/"}});
        QCOMPARE(private_set.arguments.trimmed(), QString("--new-window --incognito \"https://example.org/\""));
#ifdef Q_OS_WIN
        browser.path = "C:/Program Files/Opera/launcher.exe";
#else
        browser.path = "/usr/share/applications/opera.desktop";
#endif
        QCOMPARE(Application::browser_family(browser), "opera");
        QVERIFY(!foradeck::browser_devtools_file(browser).isEmpty());
#ifdef Q_OS_WIN
        browser.path = "C:/Program Files/Other/launcher.exe";
        QVERIFY(Application::browser_family(browser).isEmpty());
#else
        browser.path = "/usr/lib/opera-gx/opera";
        QCOMPARE(Application::browser_family(browser), "opera-gx");
        browser.path = "/usr/lib/x86_64-linux-gnu/opera-gx-stable/opera";
        QCOMPARE(Application::browser_family(browser), "opera-gx");
#endif
    }

    void reads_opera_default_sessions() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
#ifdef Q_OS_WIN
        const char *config_variable = "APPDATA";
        const auto opera_root = directory.filePath("Opera Software/Opera Stable");
        const auto gx_root = directory.filePath("Opera Software/Opera GX Stable");
        const QString opera_target = "C:/Program Files/Opera/opera.exe";
        const QString gx_target = "C:/Program Files/Opera GX/opera.exe";
#else
        const char *config_variable = "XDG_CONFIG_HOME";
        const auto opera_root = directory.filePath("opera");
        const auto gx_root = directory.filePath("opera-gx");
        const QString opera_target = "/usr/bin/opera";
        const QString gx_target = "/usr/bin/opera-gx";
#endif
        const auto original_config = qgetenv(config_variable);
        const auto restore_config = qScopeGuard([&] {
            if (original_config.isNull())
                qunsetenv(config_variable);
            else
                qputenv(config_variable, original_config);
        });
        QVERIFY(qputenv(config_variable, QFile::encodeName(directory.path())));
        const auto bytes = chromium_session_fixture();
        for (const auto &profile : {opera_root + "/Default", gx_root}) {
            QVERIFY(QDir().mkpath(profile + "/Sessions"));
            QFile file(profile + "/Sessions/Session_100");
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write(bytes), bytes.size());
        }

        app_record browser;
        browser.path = opera_target;
        auto windows = foradeck::saved_browser_windows(browser, {});
        QCOMPARE(windows.size(), 1);
        QCOMPARE(windows.front().family, "opera");
        QCOMPARE(windows.front().profile_id, "profile:Default");
        QCOMPARE(foradeck::browser_devtools_file(browser), opera_root + "/DevToolsActivePort");

        browser.path = gx_target;
        windows = foradeck::saved_browser_windows(browser, {});
        QCOMPARE(windows.size(), 1);
        QCOMPARE(windows.front().family, "opera-gx");
        QCOMPARE(windows.front().profile_id, "profile:.");
        QCOMPARE(foradeck::browser_devtools_file(browser), gx_root + "/DevToolsActivePort");
        QCOMPARE(Application::with_launch_profile(browser, windows.front().profile_id).arguments, "--new-window");

        QVERIFY(QDir().rename(opera_root + "/Default/Sessions", opera_root + "/Sessions"));
        QVERIFY(QDir().mkpath(gx_root + "/Default"));
        for (const auto &target : {opera_target, gx_target}) {
            browser.path = target;
            windows = foradeck::saved_browser_windows(browser, {});
            QCOMPARE(windows.size(), 1);
            QCOMPARE(windows.front().profile_id, "profile:.");
            QCOMPARE(Application::with_launch_profile(browser, "profile:.").arguments, "--new-window");
            QCOMPARE(Application::with_launch_profile(browser, "profile:Default").arguments,
                     "--profile-directory=\"Default\"");
        }

        QVERIFY(QDir().mkpath(gx_root + "/Default/Sessions"));
        QVERIFY(QFile::copy(gx_root + "/Sessions/Session_100", gx_root + "/Default/Sessions/Session_100"));
        browser.path = gx_target;
        windows = foradeck::saved_browser_windows(browser, {});
        QCOMPARE(windows.size(), 1);
        QCOMPARE(windows.front().profile_id, "profile:Default");
        windows = foradeck::saved_browser_windows(browser, "profile:.");
        QCOMPARE(windows.size(), 1);
        QCOMPARE(windows.front().profile_id, "profile:.");
    }

#ifdef Q_OS_LINUX
    void new_instance_requires_executable_permission() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QFile script(directory.filePath("script"));
        QVERIFY(script.open(QIODevice::WriteOnly));
        QVERIFY(script.write("#!/bin/sh\nexit 0\n") > 0);
        script.close();
        constexpr auto executable = QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner;
        QVERIFY(script.setPermissions(executable));
        const auto app = Application::resolve_application(script.fileName());
        QVERIFY(Application::new_instance_error(app).isEmpty());

        QVERIFY(script.setPermissions(executable & ~QFileDevice::ExeOwner));
        QVERIFY(QFileInfo(script).isFile());
        QVERIFY(!QFileInfo(script).isExecutable());
        // Losing execute permission must not make discovery treat the file as missing.
        QVERIFY(Application::target_available(app));
        QVERIFY(!Application::new_instance_error(app).isEmpty());

        QVERIFY(script.setPermissions(executable));
        QVERIFY(Application::new_instance_error(app).isEmpty());
    }
#endif

    void reads_firefox_session_tabs() {
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        QDir directory(profile.path());
        QVERIFY(directory.mkpath("sessionstore-backups"));
        const QByteArray json =
            "{\"windows\":[{\"selected\":2,\"tabs\":["
            "{\"index\":2,\"entries\":[{\"url\":\"https://example.org/old\"},"
            "{\"url\":\"https://example.org/first\",\"title\":\"First\"}]},"
            "{\"index\":1,\"lastAccessed\":1795876799000,\"image\":\"data:image/png;base64,YQ==\","
            "\"entries\":[{\"url\":\"https://example.org/second\",\"title\":\"Second\"}]},"
            "{\"index\":1,\"entries\":[{\"url\":\"about:config\"}]}]},"
            "{\"isPrivate\":true,\"tabs\":[{\"index\":1,\"entries\":[{\"url\":\"https://example.org/private\"}]}]}]}";
        const auto bytes = firefox_session_fixture(json);
        QFile file(directory.filePath("sessionstore-backups/recovery.jsonlz4"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(bytes), bytes.size());
        file.close();

        const auto windows = foradeck::read_browser_session(profile.path(), "firefox");
        QCOMPARE(windows.size(), 1);
        QCOMPARE(windows.front().active_title, "Second");
        QCOMPARE(windows.front().last_active_ms, qint64{1795876799000});
        QCOMPARE(windows.front().links.size(), 2);
        QCOMPARE(windows.front().links.front().url, "https://example.org/first");
        QCOMPARE(windows.front().links.back().url, "https://example.org/second");
        QCOMPARE(windows.front().links.back().favicon, QUrl("data:image/png;base64,YQ=="));

        auto mixed = json;
        mixed.replace("\"selected\":2", "\"selected\":3");
        mixed.replace("\"about:config\"", "\"about:config\",\"title\":\"Excluded\"");
        const auto mixed_bytes = firefox_session_fixture(mixed);
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(mixed_bytes), mixed_bytes.size());
        file.close();
        const auto filtered = foradeck::read_browser_session(profile.path(), "firefox");
        QCOMPARE(filtered.size(), 1);
        QCOMPARE(filtered.front().links.size(), 2);
        QVERIFY(filtered.front().active_title.isEmpty());
    }

    void reads_chromium_session_tabs() {
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        QDir directory(profile.path());
        QVERIFY(directory.mkpath("Sessions"));
        const auto bytes = chromium_session_fixture();
        QFile file(directory.filePath("Sessions/Session_100"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QCOMPARE(file.write(bytes), bytes.size());
        file.close();
        QVERIFY(write_chromium_favicon_fixture(profile.filePath("Favicons"), QByteArray("image")));

        for (const auto family : {"chrome", "edge", "brave", "opera", "opera-gx"}) {
            const auto windows = foradeck::read_browser_session(profile.path(), family);
            QCOMPARE(windows.size(), 1);
            QCOMPARE(windows.front().family, QString(family));
            QCOMPARE(windows.front().active_title, "page");
            QCOMPARE(windows.front().links.size(), 2);
            QCOMPARE(windows.front().links.front().url, "https://example.org/first");
            QCOMPARE(windows.front().links.back().url, "https://example.org/second");
            QCOMPARE(windows.front().links.back().favicon_data, QByteArray("image"));
        }
    }

    void incomplete_chromium_update_marks_the_preview() {
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        QVERIFY(QDir().mkpath(profile.filePath("Sessions")));
        QFile file(profile.filePath("Sessions/Session_100"));
        for (const auto &suffix : {QByteArray::fromHex("0c"), QByteArray::fromHex("05000714000000"),
                                   QByteArray::fromHex("0d0006080000001400000000000000")}) {
            const auto bytes = chromium_session_fixture() + suffix;
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write(bytes), bytes.size());
            file.close();
            const auto preview = foradeck::read_browser_session(profile.path(), "chrome");
            QCOMPARE(preview.size(), 1);
            QVERIFY(preview.front().truncated);
            QVERIFY(!foradeck::begin_browser_tab_check(profile.path(), "chrome", false));
        }
    }

    void latest_browser_window_is_chosen_before_icon_loading() {
        QTemporaryDir root;
        QVERIFY(root.isValid());
        QVector<std::pair<QString, QString>> directories;
        for (int i = 0; i < 2; ++i) {
            const auto id = QString::number(i);
            const auto profile = root.filePath(id);
            directories.append({"profile:" + id, profile});
            QVERIFY(QDir().mkpath(profile + "/Sessions"));
            const auto bytes =
                chromium_session_fixture("https://example.org/first", 11644473600000000LL + (i + 1) * 1000);
            QFile file(profile + "/Sessions/Session_100");
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write(bytes), bytes.size());
            file.close();
            QVERIFY(write_chromium_favicon_fixture(profile + "/Favicons", id.toUtf8()));
        }
        std::stop_source stop;
        const auto windows = foradeck::read_browser_profiles(directories, "chrome", stop.get_token(), true);
        QCOMPARE(windows.size(), 1);
        QCOMPARE(windows.front().profile_id, "profile:1");
        QCOMPARE(windows.front().links.back().favicon_data, "1");
        stop.request_stop();
        QVERIFY(foradeck::read_browser_profiles(directories, "chrome", stop.get_token(), false).isEmpty());
    }

    void browser_icons_share_data_and_obey_the_snapshot_budget() {
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        const QByteArray png(256 * 1024, 'x');
        QVERIFY(write_chromium_favicon_fixture(profile.filePath("Favicons"), png, 33));
        QVector<browser_capture_window> windows(2);
        for (int group = 0; group < 2; ++group)
            for (int i = 0; i < 33; ++i)
                windows[group].links.append({{}, QString("https://example.org/%1#%2").arg(i).arg(group), {}});
        QCOMPARE(foradeck::load_browser_favicons(profile.path(), "chrome", windows), 0);
        for (int i = 0; i < 32; ++i) {
            QCOMPARE(windows[0].links[i].favicon_data, png);
            QVERIFY(windows[0].links[i].favicon_data.constData() == windows[1].links[i].favicon_data.constData());
        }
        QVERIFY(windows[0].links.back().favicon_data.isEmpty());
        QVERIFY(windows[1].links.back().favicon_data.isEmpty());

        QVector<browser_capture_window> live(1);
        const QString prefix = "data:image/png;base64,";
        const auto icon = QUrl(prefix + QString(256 * 1024 - prefix.size(), 'a'));
        for (int i = 0; i < 33; ++i)
            live.front().links.append({{}, QString("https://example.org/%1").arg(i), icon});
        QCOMPARE(foradeck::load_browser_favicons({}, "chrome", live), 0);
        QVERIFY(!live.front().links.at(31).favicon.isEmpty());
        QVERIFY(live.front().links.last().favicon.isEmpty());
    }

    void devtools_prioritizes_verified_discovery_before_both_limits() {
        const QString url = "https://example.org/repeated";
        for (const int count : {64, 65, 257}) {
            QJsonArray targets, discovery;
            const auto append = [&](const QString &id, const QString &context) {
                targets.append(QJsonObject{{"targetId", id},
                                           {"browserContextId", context},
                                           {"type", "page"},
                                           {"url", url},
                                           {"title", "Title " + id}});
                discovery.prepend(QJsonObject{{"id", id}, {"type", "page"}, {"url", url}});
            };
            for (int i = 0; i < count; ++i)
                append(QString::number(i), "default");
            append("duplicate", "default");
            append("private", "other");
            QStringList calls;
            const auto lookup = [&](const QString &id) {
                calls.append(id);
                return id == "duplicate" ? 1 : count - id.toInt();
            };
            const auto result =
                browser_session_detail::devtools_windows(targets, discovery, "default", "chrome", lookup);
            QCOMPARE(result.windows.size(), 64);
            QCOMPARE(calls.size(), qMin(256, count + 1));
            QVERIFY(!calls.contains("private"));
            const auto &active = result.windows.front();
            QVERIFY(active.was_active);
            QCOMPARE(active.truncated, count > 64);
            QCOMPARE(active.window_id, 1);
            QCOMPARE(active.title, "Title duplicate");
            QCOMPARE(active.links.size(), 2);
            QCOMPARE(active.links.front().url, active.links.back().url);
            QCOMPARE(result.target_ids.front(), QStringList({QString::number(count - 1), "duplicate"}));
            QCOMPARE(active.links.front().title, "Title " + QString::number(count - 1));
            QCOMPARE(active.links.back().title, "Title duplicate");
            for (const auto &family : {QString("edge"), QString("chrome")}) {
                const auto fallback = browser_session_detail::devtools_windows(
                    targets, family == "edge" ? discovery : QJsonArray{}, "default", family, lookup);
                QVERIFY(!fallback.windows.isEmpty());
                QVERIFY(std::ranges::all_of(fallback.windows,
                                            [](const auto &window) { return !window.was_active && window.truncated; }));
            }
            std::stop_source stop;
            stop.request_stop();
            calls.clear();
            QVERIFY(browser_session_detail::devtools_windows(targets, discovery, "default", "chrome", lookup,
                                                             stop.get_token())
                        .windows.isEmpty());
            QVERIFY(calls.isEmpty());
        }
    }

    void chromium_limits_preserve_recent_windows_and_valid_tabs() {
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        QVERIFY(QDir().mkpath(profile.filePath("Sessions")));
        QFile file(profile.filePath("Sessions/Session_100"));
        for (const int count : {64, 65}) {
            const auto bytes = chromium_many_windows_fixture(count);
            QVERIFY(file.open(QIODevice::WriteOnly));
            QCOMPARE(file.write(bytes), bytes.size());
            file.close();
            const auto windows = foradeck::read_browser_session(profile.path(), "chrome");
            QCOMPARE(windows.size(), 64);
            const auto active = std::ranges::find(windows, true, &browser_capture_window::was_active);
            QVERIFY(active != windows.cend());
            QCOMPARE(active->window_id, count);
            QCOMPARE(active->truncated, count == 65);
            QCOMPARE(active->links.size(), 2);
            QCOMPARE(active->links[0].url, "https://example.org/second");
            QCOMPARE(active->links[1].url, "https://example.org/first");
            QVERIFY(active->active_title.isEmpty());
        }
    }

    void browser_modes_require_dispatch_even_with_an_open_window() {
        Manager manager;
        app_record browser;
        browser.id = 1;
        browser.running = true;
        for (const auto *argument : {"--guest", "-private", "--private", "--inprivate", "--incognito", "--app=x"}) {
            browser.path = QString(argument).contains("private") ? "firefox.exe" : "chrome.exe";
            browser.arguments = argument;
            manager.catalog.applications = {browser};
            auto requested = Application::launch_mode::activate;
            const auto dispatch = [&](const app_record &, const Application::launch_mode mode) -> qint64 {
                requested = mode;
                throw DiscoveryCancelled();
            };
            QVERIFY_THROWS_EXCEPTION(
                DiscoveryCancelled,
                manager.launch_record(browser.id, Application::launch_mode::activate, {}, {}, dispatch));
            QCOMPARE(requested, Application::launch_mode::launch);
            QVERIFY_THROWS_EXCEPTION(std::invalid_argument, Application::validate_workspace_browser_arguments(browser));
        }
    }

    void one_shot_launch_keeps_configuration() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        Manager manager(directory.filePath("launch.db"), std::make_shared<std::atomic<quint64>>(0));
        manager.initialize(1);
        QVERIFY(manager.store);
        app_record record;
        record.path = QCoreApplication::applicationFilePath();
        record.name = "Fixture";
        record.arguments = "--saved";
        const auto id = manager.store->save_application(record);
        manager.refresh();
        const auto expected = manager.catalog.applications.front();
        const QStringList input{"", "folder with spaces", "Игра", "quote\"here", "end\\", "a\\\\\"b", "$x", "'"};
        const auto allowed = std::make_shared<std::atomic_bool>(true);
        int dispatches = 0;
        app_record seen;
        auto actual_mode = Application::launch_mode::activate;
        const auto run = [&](one_shot_launch options) {
            manager.launch_record(
                id, Application::launch_mode::activate, {}, {},
                [&](const app_record &value, Application::launch_mode mode) {
                    seen = value;
                    actual_mode = mode;
                    ++dispatches;
                    return 42;
                },
                {}, {}, options);
        };
        one_shot_launch options{expected, input, allowed};
        run(options);
        QCOMPARE(dispatches, 1);
        QCOMPARE(actual_mode, Application::launch_mode::launch);
        QCOMPARE(manager.store->read().applications.front().arguments, "--saved");
        QCOMPARE(manager.catalog.applications.front().configuration_id, expected.configuration_id);
        QStringList decoded;
#ifdef Q_OS_WIN
        int count = 0;
        const auto argv = CommandLineToArgvW(("fixture " + seen.arguments).toStdWString().c_str(), &count);
        QVERIFY(argv);
        for (int i = 1; i < count; ++i)
            decoded.append(QString::fromWCharArray(argv[i]));
        LocalFree(argv);
#else
        for (const auto &arg : foradeck::split_launch_arguments(seen.arguments.toStdString()))
            decoded.append(QString::fromStdString(arg));
#endif
        QCOMPARE(decoded, input);
        options.arguments = QStringList{QString(32768, 'z')};
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument, run(options));
        options.arguments = QStringList{QString(QChar::Null)};
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument, run(options));
        options.arguments.reset();
        options.expected.path += ".changed";
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument, run(options));
        options.expected = expected;
        allowed->store(false);
        QVERIFY_THROWS_EXCEPTION(DiscoveryCancelled, run(options));
        QCOMPARE(dispatches, 1);
        for (const auto *kind : {"steam", "system_uri", "aumid"}) {
            record.target_kind = kind;
            QVERIFY_THROWS_EXCEPTION(std::invalid_argument, Application::with_arguments(record, input));
        }
    }

    void workspace_launch() {
        QFETCH(bool, current_generation);
        QFETCH(bool, current_configuration);
        QFETCH(bool, platform_accepts);
        QFETCH(operation_state, expected_state);
        QFETCH(operation_error_source, expected_source);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        Manager manager(directory.filePath("profile.db"), std::make_shared<std::atomic<quint64>>(0));
        manager.initialize(1);
        QVERIFY(manager.store);
        app_record app;
        app.path = QCoreApplication::applicationFilePath();
        app.name = "Fixture";
        const auto id = manager.store->save_application(app);
        manager.refresh();
        const auto &apps = manager.catalog.applications;
        QCOMPARE(apps.size(), 1);
        const launch_context context{launch_origin::workspace, 5,
                                     apps.front().configuration_id + (current_configuration ? 0 : 1)};
        const auto generation = std::make_shared<std::atomic<quint64>>(current_generation ? 5 : 6);
        int dispatches = 0;
        const auto launch = [&](const app_record &selected, Application::launch_mode mode) -> qint64 {
            ++dispatches;
            if (!platform_accepts)
                throw std::runtime_error("fixture launch failure");
            return selected.id == id && mode == Application::launch_mode::launch ? 42 : 0;
        };
        QSignalSpy launched(&manager, &Manager::launched);
        manager.execute(
            17, "workspace_launch",
            [&](Manager &worker) {
                worker.launch_record(id, Application::launch_mode::launch, context, generation, launch);
            },
            operation_error_source::platform);
        QCOMPARE(dispatches, current_generation && current_configuration ? 1 : 0);
        QCOMPARE(launched.count(), 1);
        const auto args = launched.takeFirst();
        QCOMPARE(args[0].toLongLong(), id);
        const auto result = args[1].value<operation_result>();
        QCOMPARE(result.id, quint64{17});
        QCOMPARE(result.operation, "workspace_launch");
        QCOMPARE(result.state, expected_state);
        QCOMPARE(result.error.source, expected_source);
        const bool succeeded = expected_state == operation_state::completed;
        QCOMPARE(args[3].toLongLong(), succeeded ? 42 : 0);
        const auto saved = manager.store->read().applications;
        QCOMPARE(saved.size(), 1);
        QCOMPARE(saved.front().launch_count, succeeded ? 1 : 0);
        QCOMPARE(saved.front().last_launch > 0, succeeded);
    }

    void scenario_preflight_reports_only_enabled_invalid_steps() {
        app_record app;
        app.id = 1;
        app.name = "Editor";
        app.path = QCoreApplication::applicationFilePath();
        scenario_record scenario;
        scenario.steps = {{99, 0, false, {}}, {app.id, 0, true, {}}};
        QVERIFY(Manager::scenario_issues(scenario, {app}).isEmpty());
        scenario.steps.append({99, 0, true, {}});
        scenario.steps.append({app.id, -1, true, {}});
        const auto issues = Manager::scenario_issues(scenario, {app});
        QCOMPARE(issues.size(), 2);
        QVERIFY(issues[0].contains("Step 3"));
        QVERIFY(issues[0].contains("Missing application"));
        QVERIFY(issues[1].contains("Step 4"));
        QVERIFY(issues[1].contains("delay"));
        scenario.steps = {{app.id, 0, false, {}}};
        QVERIFY(!Manager::scenario_issues(scenario, {app}).isEmpty());
    }

#ifdef Q_OS_LINUX
    void scenario_preflight_checks_activation_only_overrides() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QFile file(directory.filePath("org.example.Editor.desktop"));
        const QByteArray header = "[Desktop Entry]\nType=Application\nName=Editor\nDBusActivatable=true\n";
        const auto write_entry = [&](const QByteArray &body) {
            if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
                return false;
            const auto written = file.write(body);
            file.close();
            return written == body.size();
        };
        QVERIFY(write_entry(header + "Path=" + QFile::encodeName(directory.path()) + "\n"));
        auto app = Application::resolve_application(file.fileName());
        QVERIFY(app.working_directory.isEmpty());
        app.id = 1;
        scenario_record scenario;
        scenario.steps = {{ app.id, 0, true, {} }};
        QVERIFY(Manager::scenario_issues(scenario, {app}).isEmpty());
        QVERIFY(write_entry(header + "Path=" + QFile::encodeName(directory.filePath("removed")) + "\n"));
        QVERIFY(Manager::scenario_issues(scenario, {app}).isEmpty());
        app.arguments = "--custom";
        QCOMPARE(Manager::scenario_issues(scenario, {app}).size(), 1);
        app.arguments.clear();
        app.working_directory = directory.path();
        QCOMPARE(Manager::scenario_issues(scenario, {app}).size(), 1);
        QVERIFY(write_entry(header + "Exec=\"" + QFile::encodeName(QCoreApplication::applicationFilePath()) + "\"\n"));
        QVERIFY(Manager::scenario_issues(scenario, {app}).isEmpty());
    }

    void scenario_preflight_checks_terminal_availability() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto old_path = qgetenv("PATH");
        const auto old_terminal = qgetenv("TERMINAL");
        const auto restore_env = qScopeGuard([&] {
            if (old_path.isNull())
                qunsetenv("PATH");
            else
                qputenv("PATH", old_path);
            if (old_terminal.isNull())
                qunsetenv("TERMINAL");
            else
                qputenv("TERMINAL", old_terminal);
        });
        QVERIFY(qputenv("PATH", QFile::encodeName(directory.path())));
        QVERIFY(qunsetenv("TERMINAL"));
        const auto executable = QCoreApplication::applicationFilePath();
        QVERIFY(!executable.contains('"'));
        const auto fixture = [&](const QString &name, const bool terminal) {
            QFile file(directory.filePath(name + ".desktop"));
            if (!file.open(QIODevice::WriteOnly))
                return QString{};
            const auto body = QString("[Desktop Entry]\nType=Application\nName=Fixture\nExec=\"%1\"\nTerminal=%2\n")
                                  .arg(executable, terminal ? "true" : "false")
                                  .toUtf8();
            return file.write(body) == body.size() ? file.fileName() : QString{};
        };
        auto app = Application::resolve_application(fixture("terminal", true));
        app.id = 1;
        scenario_record scenario;
        scenario.steps = {{ app.id, 0, true, {} }};
        const auto issues = Manager::scenario_issues(scenario, {app});
        QCOMPARE(issues.size(), 1);
        QVERIFY(issues.front().contains("requires a terminal"));
        QVERIFY(qputenv("TERMINAL", '"' + QFile::encodeName(executable) + '"'));
        QVERIFY(Manager::scenario_issues(scenario, {app}).isEmpty());
        QVERIFY(qunsetenv("TERMINAL"));
        app.path = fixture("windowed", false);
        QVERIFY(!app.path.isEmpty());
        QVERIFY(Manager::scenario_issues(scenario, {app}).isEmpty());
    }
#endif

    void monitoring_switches_keep_running_detection() {
        Manager manager({}, std::make_shared<std::atomic<quint64>>(0));
        app_record app;
        app.path = QCoreApplication::applicationFilePath();
        manager.catalog.applications = {app};
        const auto &current = manager.catalog.applications.front();
        manager.set_process_monitoring(false, false);
        manager.poll();
        QVERIFY(current.running);
        QVERIFY(current.memory_bytes < 0);
        QVERIFY(current.cpu_percent < 0);
        manager.set_process_monitoring(true, false);
        manager.poll();
        QVERIFY(current.running);
        QVERIFY(current.memory_bytes > 0);
        QVERIFY(current.cpu_percent < 0);
        manager.set_process_monitoring(false, true);
        manager.poll();
        QVERIFY(current.running);
        QVERIFY(current.memory_bytes < 0);
        QVERIFY(current.cpu_percent < 0);
        manager.poll();
        QVERIFY(current.cpu_percent >= 0 && current.cpu_percent <= 100);
    }
};

QTEST_GUILESS_MAIN(LaunchTest)
#include "launch_test.moc"
