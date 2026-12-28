#include <QCoreApplication>
#include <QDir>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include "PluginProtocol.h"
#include "PluginRunner.h"

namespace {

QString worker_path() {
#ifdef Q_OS_WIN
    constexpr auto filename = "foradeck-plugin-host.exe";
#else
    constexpr auto filename = "foradeck-plugin-host";
#endif
    return QDir(QCoreApplication::applicationDirPath()).filePath(filename);
}

} // namespace

class PluginRunnerTest final : public QObject {
    Q_OBJECT
    static bool namespace_available();

private slots:
    void worker_rejects_an_unsandboxed_launch();
#ifdef Q_OS_LINUX
    void trusted_launcher_selection();
    void missing_bubblewrap_prevents_script_start();
#endif
    void request_response_and_events();
    void interrupts_a_hung_event_handler();
};

bool PluginRunnerTest::namespace_available() {
#ifdef Q_OS_LINUX
    const auto launcher = PluginRunner().sandbox_launcher();
    if (launcher.isEmpty())
        return false;
    QProcess probe;
    probe.start(launcher,
                {"--unshare-all", "--unshare-user", "--disable-userns", "--as-pid-1", "--die-with-parent",
                 "--new-session", "--uid", "65534", "--gid", "65534", "--ro-bind", "/", "/", "--", "/usr/bin/true"});
    return probe.waitForFinished(3000) && probe.exitStatus() == QProcess::NormalExit && probe.exitCode() == 0;
#else
    return true;
#endif
}

void PluginRunnerTest::worker_rejects_an_unsandboxed_launch() {
    QProcess worker;
    worker.start(worker_path(), {});
    QVERIFY2(worker.waitForFinished(5000), qPrintable(worker.errorString()));
    QCOMPARE(worker.exitStatus(), QProcess::NormalExit);
    QCOMPARE(worker.exitCode(), plugin_protocol::sandbox_exit_code);
    QVERIFY(worker.readAllStandardOutput().isEmpty());
}

#ifdef Q_OS_LINUX
void PluginRunnerTest::trusted_launcher_selection() {
    const QString primary = "/usr/bin/bwrap";
    const QString secondary = "/bin/bwrap";
    const QString custom = "/opt/tools/bwrap";
    const auto choose = [](const QString &configured, const QStringList &available) {
        const PluginRunner runner(PluginRunner::launcher_paths(configured), nullptr);
        return runner.sandbox_launcher(
            [&](const QString &path) { return available.contains(path) ? path : QString{}; });
    };
    QCOMPARE(choose({}, {primary, secondary}), primary);
    QCOMPARE(choose({}, {secondary}), secondary);
    QCOMPARE(choose(custom, {primary, custom}), custom);
    QVERIFY(choose(custom, {primary}).isEmpty());
    QVERIFY(choose({}, {custom}).isEmpty());
    QVERIFY(choose({}, {}).isEmpty());
}

void PluginRunnerTest::missing_bubblewrap_prevents_script_start() {
    const QTemporaryDir directory;
    QVERIFY(directory.isValid());
    PluginRunner runner({QDir(directory.path()).filePath("missing-bwrap")}, nullptr);
    QSignalSpy failed(&runner, &PluginRunner::failed);
    QSignalSpy ready(&runner, &PluginRunner::ready);
    QVERIFY(!runner.start("foradeck.ui.themes.publish({});"));
    QCOMPARE(failed.size(), 1);
    QVERIFY(failed.front().front().toString().contains("Bubblewrap"));
    QVERIFY(ready.isEmpty());
}
#endif

void PluginRunnerTest::request_response_and_events() {
    if (!namespace_available()) {
        if (qEnvironmentVariableIsSet("FORADECK_REQUIRE_PLUGIN_SANDBOX"))
            QFAIL("Required Bubblewrap namespaces are unavailable.");
        QSKIP("This environment cannot create the required bubblewrap namespaces");
    }

    PluginRunner runner;
    QSignalSpy failure(&runner, &PluginRunner::failed);
    QSignalSpy ready(&runner, &PluginRunner::ready);
    QSignalSpy requests(&runner, &PluginRunner::message);
    const QByteArray script = R"JS(
        const apps = foradeck.catalog.applications;
        const tags = foradeck.catalog.tags;
        if (typeof Qt !== 'undefined' || typeof require !== 'undefined' ||
                typeof XMLHttpRequest !== 'undefined' || !Object.isFrozen(foradeck))
            throw new Error('Unexpected ambient API');

        const unsubscribe = tags.onChanged(() => {
            unsubscribe();
            tags.get('changed');
        });
        apps.get('9007199254740993').then(entry => tags.get(entry.id));
        foradeck.scenarios.list().catch(error => tags.get(error.code));
        foradeck.ui.panels.onInteraction(data => tags.get(data.action));
    )JS";
    QVERIFY(runner.start(script));
    QTRY_VERIFY_WITH_TIMEOUT(!ready.isEmpty() || !failure.isEmpty(), 8500);
    QVERIFY2(failure.isEmpty(), failure.isEmpty() ? "" : qPrintable(failure.front().front().toString()));
    QCOMPARE(requests.size(), 2);

    const auto get = requests.at(0).at(0).toJsonObject();
    const auto list = requests.at(1).at(0).toJsonObject();
    QCOMPARE(get.value("method").toString(), "catalog.applications.get");
    QCOMPARE(get.value("params").toObject().value("id").toString(), "9007199254740993");
    QCOMPARE(list.value("method").toString(), "scenarios.list");
    QVERIFY(runner.send({{"id", get.value("id")}, {"result", QJsonObject{{"id", "9007199254740993"}}}}));
    QVERIFY(runner.send({{"id", list.value("id")}, {"error", QJsonObject{{"code", "permission_denied"}}}}));
    QVERIFY(runner.send({{"event", "catalog.tags.changed"}, {"data", QJsonObject{}}}));
    QVERIFY(runner.send({{"event", "catalog.tags.changed"}, {"data", QJsonObject{}}}));
    QVERIFY(runner.send({{"event", "ui.panels.interaction"}, {"data", QJsonObject{{"action", "open"}}}}));
    QTRY_VERIFY_WITH_TIMEOUT(requests.size() >= 6 || !failure.isEmpty(), 3000);
    QVERIFY(failure.isEmpty());
    QCOMPARE(requests.size(), 6);
    QStringList values;
    for (qsizetype i = 2; i < requests.size(); ++i) {
        const auto request = requests.at(i).at(0).toJsonObject();
        QCOMPARE(request.value("method").toString(), "catalog.tags.get");
        values.append(request.value("params").toObject().value("id").toString());
    }
    values.sort();
    QCOMPARE(values, QStringList({"9007199254740993", "changed", "open", "permission_denied"}));
    runner.stop();
    QVERIFY(!runner.send({{"event", "catalog.tags.changed"}, {"data", QJsonObject{}}}));
}

void PluginRunnerTest::interrupts_a_hung_event_handler() {
    if (!namespace_available()) {
        if (qEnvironmentVariableIsSet("FORADECK_REQUIRE_PLUGIN_SANDBOX"))
            QFAIL("Required Bubblewrap namespaces are unavailable.");
        QSKIP("This environment cannot create the required bubblewrap namespaces");
    }

    PluginRunner runner;
    QSignalSpy failure(&runner, &PluginRunner::failed);
    QSignalSpy ready(&runner, &PluginRunner::ready);
    QVERIFY(runner.start("foradeck.workspaces.onChanged(() => { for (;;) {} });"));
    QTRY_VERIFY_WITH_TIMEOUT(!ready.isEmpty() || !failure.isEmpty(), 8500);
    QVERIFY2(failure.isEmpty(), failure.isEmpty() ? "" : qPrintable(failure.front().front().toString()));
    QVERIFY(runner.send({{"event", "workspaces.changed"}, {"data", QJsonObject{}}}));
    QTRY_COMPARE_WITH_TIMEOUT(failure.size(), 1, 6500);
    QCOMPARE(failure.front().front().toString(), PluginRunner::tr("The plugin worker stopped responding."));
}

QTEST_GUILESS_MAIN(PluginRunnerTest)

#include "plugin_runner_test.moc"
