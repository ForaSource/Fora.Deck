#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <cstdio>
#include <QApplication>
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLineEdit>
#include <QMainWindow>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QScopeGuard>
#include <QSemaphore>
#include <QSlider>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeWidget>
#include <QUuid>
#include <stdexcept>
#include <thread>

#include "ActivityHistory.h"
#include "appearance.h"
#include "Application.h"
#include "Database.h"
#include "desktop_fixture.h"
#include "DesktopService.h"
#include "Heartbeat.h"
#include "PathHelpers.h"
#include "PluginPresentation.h"
#include "ProfileSettings.h"
#include "system_monitor.h"
#include "usage_charts.h"
#include "WorkspaceCoordinator.h"
#ifdef Q_OS_WIN
#include "Windows/ProcessIdentity.h"
#elif defined(Q_OS_LINUX)
#include "Linux/ProcessIdentity.h"
#endif

namespace {
bool system_integration_enabled() {
#ifdef Q_OS_WIN
    // The existing Windows CI job exercises the native sampler and the private desktop.
    if (qgetenv("GITHUB_ACTIONS") == "true")
        return true;
#endif
    return qEnvironmentVariableIntValue("FORADECK_TEST_SYSTEM_INTEGRATION") == 1;
}

#ifdef _WIN32
int window_fixture(const QString &name) {
    // Keep both fixture windows on a private desktop. No test ever switches the user's input desktop.
    const auto original = GetThreadDesktop(GetCurrentThreadId());
    const auto desktop = CreateDesktopW(name.toStdWString().c_str(), nullptr, nullptr, 0,
                                        DESKTOP_CREATEWINDOW | DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS, nullptr);
    if (!desktop)
        return 2;
    const auto cleanup = qScopeGuard([&] {
        SetThreadDesktop(original);
        CloseDesktop(desktop);
    });
    if (!SetThreadDesktop(desktop))
        return 2;
    WNDCLASSW type{};
    type.hInstance = GetModuleHandleW(nullptr);
    type.lpfnWndProc = DefWindowProcW;
    type.lpszClassName = L"ForaDeckMonitorFixture";
    if (!RegisterClassW(&type))
        return 3;
    const auto create = [&](const wchar_t *title) {
        const auto window = CreateWindowW(type.lpszClassName, title, WS_OVERLAPPEDWINDOW | WS_VISIBLE, 10, 10, 320, 240,
                                          nullptr, nullptr, type.hInstance, nullptr);
        if (window)
            ShowWindow(window, SW_SHOWNOACTIVATE);
        return window;
    };
    const auto first = create(L"Test first");
    const auto second = create(L"Test second");
    if (!first || !second)
        return 3;
    std::puts("ready");
    std::fflush(stdout);
    MSG event{};
    while ((IsWindow(first) || IsWindow(second)) && GetMessageW(&event, nullptr, 0, 0) > 0) {
        TranslateMessage(&event);
        DispatchMessageW(&event);
    }
    return 0;
}
#endif

Heartbeat::system_sample snapshot(double time) {
    Heartbeat::system_sample result;
    result.available = true;
    result.cpu_seconds = 8 * time;
    result.idle_seconds = 2 * time;
    result.memory_bytes = 900;
    result.total_memory_bytes = 1024;
    result.processes = {{{1, 150, time, 30}, "Browser", "/app/browser"},
                        {{2, 60, 2 * time, 40}, "Browser", "/app/browser"},
                        {{3, 10, 0, 27}, "Editor", "/app/editor"}};
    return result;
}

class FixtureWindows final : public WorkspaceWindowBackend {
public:
    workspace_window target;
    std::atomic_bool recycled{false};
    std::atomic_int activations{0};
    std::atomic_int close_requests{0};

    workspace_desktop snapshot() override { return {}; }
    bool place(const workspace_window &, const QRect &, bool) override { return false; }
    bool activate(const workspace_window &selected) override {
        ++activations;
        return same_workspace_window(selected, target);
    }
    bool request_close(const workspace_window &selected) override {
        ++close_requests;
        return same_workspace_window(selected, target);
    }
    QVector<workspace_window> monitor_windows() override {
        auto current = target;
        if (recycled)
            ++current.process_birth;
        return {current};
    }
};

struct fixture {
    QTemporaryDir directory;
    const QString path = directory.isValid() && !directory.path().isEmpty()
                             ? directory.filePath("library.db")
                             : throw std::runtime_error("Cannot create the temporary monitor profile");
    Database db{path};
    QMainWindow main;
    fixture() {
        QSettings settings(directory.filePath("settings.ini"), QSettings::IniFormat);
        settings.setValue("onboarding/completed", false);
        settings.sync();
        if (settings.status() != QSettings::NoError)
            throw std::runtime_error("Cannot initialize the temporary monitor profile");
    }

    static desktop_environment isolated_environment() {
        auto environment = fixture_environment();
        environment.window_backend = std::make_unique<FixtureWindows>();
        return environment;
    }
};

QJsonObject first_window(const SystemMonitor &monitor, const bool titles) {
    for (int offset = 0;; offset += 100) {
        const auto page = monitor.running(offset, 100, true, titles);
        for (const auto &app : page.value("apps").toArray()) {
            const auto list = app.toObject().value("windows").toArray();
            if (!list.isEmpty())
                return list.first().toObject();
        }
        if (offset + 100 >= page.value("total").toInt())
            return {};
    }
}
}

class SystemMonitorTest : public QObject {
    Q_OBJECT

private slots:
    void indexing_uses_an_isolated_sample_without_touching_process_history() {
        fixture test;
        DesktopService service(nullptr, test.directory.path(), test.path, {}, fixture::isolated_environment());
        monitor_environment environment;
        environment.sample_system = [](bool, bool) { return Heartbeat::system_sample{}; };
        environment.sample_processing = [](const QSet<quint32> &pids, bool, bool) {
            processing_budget::reading sample;
            sample.cpu = pids.contains(42) ? 76 : 80;
            return sample;
        };
        SystemMonitor monitor(service, std::make_unique<FixtureWindows>(), std::move(environment));
        double result = -1;
        monitor.sample_processing({42}, [&](const auto &sample) { result = sample.cpu; });
        QTRY_COMPARE(result, 76.);
        QCOMPARE(monitor.summary().value("available").toBool(), false);
    }

    void indexing_reacts_immediately_but_recovers_only_after_stable_samples() {
        using namespace processing_budget;
        Governor policy;
        reading sample;
        sample.cpu = 10;
        sample.own_cpu = 8;
        sample.io_pressure = 2;
        sample.gpu = 4;
        sample.total_ram = 16LL << 30;
        sample.free_ram = 6LL << 30;
        sample.total_vram = sample.free_vram = 4LL << 30;
        sample.processors = 8;
        sample.idle = true;
        sample.supply = power::mains;
        const auto step = [&](bool game = false, bool boost = false, bool measured = true) {
            policy.update({}, sample, game, boost, true, measured);
            return policy.current();
        };
        auto value = step();
        QCOMPARE(value.target.cpu, 70);
        QCOMPARE(value.target.gpu, 80);
        value = step(true, true);
        QCOMPARE(value.target.cpu, 1);
        QCOMPARE(value.target.gpu, 0);
        for (int n = 0; n < 4; ++n)
            QCOMPARE(step(false, false, false).target.cpu, 1);
        QCOMPARE(step().target.cpu, 1);
        QCOMPARE(step().target.cpu, 1);
        QCOMPARE(step().target.cpu, 3);
        sample.own_cpu = 0;
        for (auto cpu : {71, 69, 71, 69, 71}) {
            sample.cpu = cpu;
            QVERIFY(step().target.cpu <= 3);
        }
        sample.supply = power::battery;
        sample.cpu = 2;
        value = step(false, true);
        QVERIFY(value.target.cpu <= 3);
        QCOMPARE(value.target.gpu, 0);
        sample.supply = power::mains;
        for (int n = 0; n < 21; ++n)
            value = step();
        QCOMPARE(value.target.cpu, 70);
        // Spikes in our own CPU use throttle the worker without treating it as another game.
        sample.cpu = 98;
        sample.own_cpu = 90;
        value = step();
        QVERIFY(!value.suspended);
        QVERIFY(value.duty < 100);
        sample.own_cpu = 0;
        QVERIFY(step().suspended);
        for (auto cpu : {86, 84, 86, 84, 86, 65, 65}) {
            sample.cpu = cpu;
            QVERIFY(step().suspended);
        }
        QVERIFY(!step().suspended);
        sample.free_ram = 100;
        value = step();
        QVERIFY(value.suspended);
        QVERIFY(value.release_sessions);
        sample.free_ram = 4LL << 30;
        sample.gpu = -1;
        for (int n = 0; n < 21; ++n)
            value = step();
        QCOMPARE(value.target.gpu, 0);
        QVERIFY(value.target.cpu <= 10);
        sample.gpu = 1;
        sample.cpu = 4;
        preferences custom{profile::custom, {6, 9, 20, 15, 5}};
        policy.update(custom, sample, false, true, true, true);
        QVERIFY(policy.current().target.cpu <= 6);
        QVERIFY(policy.current().target.gpu <= 9);
        QVERIFY(policy.current().target.disk_mib <= 5);
        policy.update(custom, sample, false, true, false, true);
        QCOMPARE(policy.current().target.gpu, 0);
    }

#ifdef Q_OS_WIN
    void protected_processes_are_not_controllable() {
        const foradeck::windows_process_identity ordinary{44, 12, 16, 1, 1, true, false};
        QVERIFY(ordinary.controllable());
        auto candidate = ordinary;
        candidate.pid = ordinary.shell;
        QVERIFY(!candidate.controllable());
        candidate.pid = ordinary.self;
        QVERIFY(!candidate.controllable());
        candidate = ordinary;
        candidate.critical = true;
        QVERIFY(!candidate.controllable());
        candidate = ordinary;
        candidate.session = 2;
        QVERIFY(!candidate.controllable());
        candidate = ordinary;
        candidate.same_logon = false;
        QVERIFY(!candidate.controllable());
    }
#elif defined(Q_OS_LINUX)
    void catalog_processes_require_unambiguous_script_paths() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const QDir root(directory.path());
        const QDir proc(root.filePath("proc"));
        QVERIFY(root.mkpath("a"));
        QVERIFY(root.mkpath("b"));
        const auto write = [](const QString &path, const QByteArray &contents) {
            QFile file(path);
            return file.open(QIODevice::WriteOnly) && file.write(contents) == contents.size();
        };
        const auto python = root.filePath("a/runtime");
        const auto other_python = root.filePath("b/python");
        const auto script = root.filePath("a/run.py");
        const auto second = root.filePath("a/other.py");
        const auto data = root.filePath("input");
        for (const auto &path : {python, other_python, script, second, data, root.filePath("b/run.py")}) {
            QVERIFY(write(path, "fixture"));
            QVERIFY(QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::ExeOwner));
        }
        QVERIFY(QFile::link(python, root.filePath("a/python")));
        const auto entry = [&](const QString &name, const QString &command) {
            app_record record;
            record.path = root.filePath(name + ".desktop");
            record.working_directory = root.filePath("a");
            const auto text =
                "[Desktop Entry]\nType=Application\nName=Test\nExec=env \"PATH=" + record.working_directory +
                "\" python " + command + '\n';
            if (!write(record.path, text.toUtf8()))
                return app_record{};
            return record;
        };
        const auto run = entry("run", "run.py");
        const auto other = entry("other", "other.py");
        const auto missing = entry("missing", "missing.py \"" + data + "\"");
        QVERIFY(!run.path.isEmpty() && !other.path.isEmpty() && !missing.path.isEmpty());
        QHash<QString, QByteArray> commands;
        const auto process = [&](const QString &pid, const QString &image, const QByteArray &arguments) {
            const QDir folder(proc.filePath(pid));
            QVERIFY(proc.mkpath(pid));
            QVERIFY(write(folder.filePath("stat"),
                          pid.toUtf8() + " (process) S " + QByteArray("0 ").repeated(18) + "100 0 0\n"));
            QVERIFY(QFile::link(image, folder.filePath("exe")));
            QVERIFY(QFile::link(root.filePath("a"), folder.filePath("cwd")));
            commands.insert(folder.filePath("cmdline"), QByteArray("python") + '\0' + arguments + '\0');
        };
        process("11", python, "run.py"); // May have changed cwd from b to a.
        process("12", other_python, script.toUtf8());
        process("13", python, script.toUtf8());
        process("14", python, QByteArray("missing.py") + '\0' + data.toUtf8());
        const auto alias = root.filePath("alias.py");
        QVERIFY(QFile::link(script, alias));
        process("16", python, alias.toUtf8());
        QHash<QString, int> reads;
        const auto reader = [&](const QString &path, qint64) {
            ++reads[path];
            return commands.value(path, "fixture");
        };
        const auto sample = [&](const QVector<app_record> &records, bool strict) {
            return foradeck::sample_catalog_processes(records, false, false, strict, proc, reader);
        };
        QVERIFY(sample({}, false).isEmpty());
        QVERIFY(reads.isEmpty());
        const auto visible = sample({run, other, missing}, false);
        QCOMPARE(visible.value(normalized_path(run.path)).size(), 3);
        QCOMPARE(visible.value(normalized_path(missing.path)).size(), 1);
        QCOMPARE(reads.value(proc.filePath("11/cmdline")), 1);
        QCOMPARE(reads.value(proc.filePath("12/cmdline")), 0);
        QCOMPARE(reads.value(proc.filePath("13/cmdline")), 1);
        const auto eligible = sample({run, other, missing}, true);
        QCOMPARE(eligible.size(), 1);
        const auto verified = eligible.value(normalized_path(run.path));
        QCOMPARE(verified.size(), 1);
        QCOMPARE(verified.front().pid, 13U);

        app_record first_script;
        first_script.path = script;
        app_record second_script;
        second_script.path = second;
        const auto interpreter = "#!" + QFile::encodeName(python) + '\n';
        commands.insert(script, interpreter);
        commands.insert(second, interpreter);
        process("15", python, script.toUtf8());
        app_record flatpak;
        flatpak.path = root.filePath("flatpak.desktop");
        app_record other_flatpak;
        other_flatpak.path = root.filePath("other-flatpak.desktop");
        const auto flatpak_entry = QByteArray("[Desktop Entry]\nType=Application\nName=Test\nX-Flatpak=");
        QVERIFY(write(flatpak.path, flatpak_entry + "org.example.Program\n"));
        QVERIFY(write(other_flatpak.path, flatpak_entry + "org.example.Other\n"));
        commands.insert(proc.filePath("12/root/.flatpak-info"), "[Application]\nname=org.example.Program\n");
        reads.clear();
        const auto multiple = sample({first_script, second_script, flatpak, other_flatpak}, true);
        QCOMPARE(multiple.size(), 2);
        QCOMPARE(multiple.value(normalized_path(flatpak.path)).size(), 1);
        QCOMPARE(multiple.value(normalized_path(script)).size(), 2);
        QCOMPARE(reads.value(script), 1);
        QCOMPARE(reads.value(second), 1);
        QCOMPARE(reads.value(proc.filePath("13/cmdline")), 1);
        QCOMPARE(reads.value(proc.filePath("12/cmdline")), 0);
        for (const auto *pid : {"11", "12", "13", "14", "15", "16"})
            QCOMPARE(reads.value(proc.filePath(QString::fromLatin1(pid) + "/root/.flatpak-info")), 1);
    }
#endif

    void sample_with_empty_catalog() {
        if (!system_integration_enabled())
            QSKIP("Native sampling requires FORADECK_TEST_SYSTEM_INTEGRATION=1.");
        const auto all = Heartbeat::sample_system(true, true);
        QVERIFY(all.available);
        QVERIFY(all.memory_bytes > 0);
        QVERIFY(all.total_memory_bytes >= all.memory_bytes);
        QVERIFY(all.cpu_seconds > 0);
#ifdef _WIN32
        if (GetActiveProcessorGroupCount() > 1)
            QCOMPARE(all.idle_seconds, -1.0);
        else
#endif
            QVERIFY(all.idle_seconds >= 0 && all.idle_seconds <= all.cpu_seconds);
        const auto own_pid = QCoreApplication::applicationPid();
        const auto current =
            std::ranges::find_if(all.processes, [own_pid](const auto &row) { return row.sample.pid == own_pid; });
        QVERIFY(current != all.processes.cend());
        QVERIFY(!current->name.isEmpty());
        QVERIFY(current->sample.start_time);
        QVERIFY(current->sample.cpu_seconds >= 0);
        QVERIFY(current->sample.memory_bytes > 0);
        QVERIFY(!Heartbeat::terminate_one(current->sample.pid, current->sample.start_time, current->executable));
        const auto unavailable = Heartbeat::sample_system(false, false);
        QVERIFY(unavailable.available);
        QCOMPARE(unavailable.memory_bytes, -1);
        QCOMPARE(unavailable.cpu_seconds, -1.0);
        QVERIFY(unavailable.packages.isEmpty());
        for (const auto &row : unavailable.processes) {
            QCOMPARE(row.sample.cpu_seconds, -1.0);
            QCOMPARE(row.sample.memory_bytes, -1);
        }
    }

    void observations_require_explicit_consent_and_identify_instances() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto settings = directory.filePath("settings.ini");
        const auto library = directory.filePath("catalog.db");
        Database database(library);
        const auto program = directory.filePath("private-browser");
        const auto editor = directory.filePath("private-editor");
        auto sample = snapshot(1);
        sample.birth_cutoff = 200;
        sample.processes = {{{1, 150}, "Private window title", program},
                            {{2, 60}, "Old launcher", "/launch/launcher"},
                            {{3, 10}, "Unavailable", {}}};
        const auto original_files = QDir(directory.path()).entryList(QDir::Files);
        ActivityHistory history(settings, library);
        history.set_catalog({program, editor, program});
        history.append(sample, 1000, 1000);
        QCOMPARE(history.status(), ActivityHistory::mode::off);
        QVERIFY(history.periods().isEmpty());
        QCOMPARE(QDir(directory.path()).entryList(QDir::Files), original_files);
        QVERIFY(history.set_mode(ActivityHistory::mode::recording));
        history.append(sample, 2000, 2000);
        QCOMPARE(history.observed(program).starts, 0);
        // Two independent instances launched by another app. A duplicate row,
        // a child and a grandchild via a helper all share the same two starts.
        sample.processes.append({{4, 201}, "Browser", program, 2});
        sample.processes.append({{5, 202}, "Browser", program, 2});
        sample.processes.append(sample.processes.last());
        sample.processes.append({{6, 203}, "Browser", program, 4});
        sample.processes.append({{7, 204}, "Other helper", "/app/helper", 5});
        sample.processes.append({{8, 205}, "Browser", program, 7});
        sample.processes.append({{9, 0}, "Protected", program});
        sample.processes.append({{10, 206}, "Editor", editor, 4});
        sample.processes.append({{11, 198}, "Already running but missed", editor});
        sample.processes[2].executable = program;
        sample.birth_cutoff = 210;
        history.append(sample, 4000, 4000);
        QCOMPARE(history.observed(program).starts, 2);
        QCOMPARE(history.observed(editor).starts, 1);
        QCOMPARE(history.observed(program).last_start_ms, 4000);
        history.append(sample, 5000, 5000);
        QCOMPARE(history.observed(program).starts, 2);
        sample.processes[0].sample.start_time = 220;
        sample.birth_cutoff = 230;
        history.append(sample, 6000, 6000);
        QCOMPARE(history.observed(program).starts, 3);
        QCOMPARE(history.observed(program).last_start_ms, 6000);
        QCOMPARE(history.periods().size(), 1);
        QCOMPARE(history.periods().front().begin_ms, 2000);
        QCOMPARE(history.periods().front().end_ms, 6000);
        // An unavailable snapshot, sleep, time reversal and a paused profile
        // all reset the baseline. None of these are evidence of a launch.
        history.append({}, 7000, 7000);
        sample.processes[0].sample.start_time = 240;
        history.append(sample, 8000, 8000);
        sample.processes[0].sample.start_time = 250;
        history.append(sample, 90000, 9000);
        sample.processes[0].sample.start_time = 260;
        history.append(sample, 85000, 10000);
        history.suspend();
        sample.processes[0].sample.start_time = 270;
        history.append(sample, 86000, 11000);
        QCOMPARE(history.observed(program).starts, 3);
        QCOMPARE(history.periods().size(), 5);
        sample.processes[0].sample.start_time = 280;
        history.append(sample, 92500, 13500);
        QCOMPARE(history.observed(program).starts, 3);
        QCOMPARE(history.periods().size(), 6);
        sample.processes[0].sample.start_time = 290;
        history.append(sample, 95010, 16000);
        QCOMPARE(history.observed(program).starts, 4);
        QCOMPARE(history.periods().size(), 6);
        QVERIFY(!history.failed());
    }

    void observations_stay_local_across_restart_pause_exclusion_and_clear() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto settings = directory.filePath("settings.ini");
        const auto library = directory.filePath("catalog.db");
        Database database(library);
        const auto program = directory.filePath("private-browser");
        const auto editor = directory.filePath("private-editor");
        auto sample = snapshot(1);
        sample.processes = {{{1, 1}, "Private conversation", program}};
        {
            ActivityHistory first(settings, library);
            first.set_catalog({program, editor});
            QVERIFY(first.set_mode(ActivityHistory::mode::recording));
            first.append(sample, 1000, 1000);
            sample.processes.append({{2, 3}, "Private conversation", program});
            sample.processes.append({{3, 4}, "Saved correspondence", editor});
            first.append(sample, 2000, 2000);
            QCOMPARE(first.observed(program).starts, 1);
            QCOMPARE(first.observed(editor).starts, 1);
        }
        // The local grant is omitted from a portable settings backup.
        QVERIFY(profile_settings::read(settings).isEmpty());
        const auto stored = QDir(directory.path()).entryList({"activity-*.json"}, QDir::Files);
        QCOMPARE(stored.size(), 1);
        {
            QFile file(directory.filePath(stored.front()));
            QVERIFY(file.open(QIODevice::ReadOnly));
            const auto body = file.readAll();
            for (const auto *value : {"private-browser", "private-editor", "conversation", "correspondence", "pid",
                                      "parent_pid", "command", "title", "executable"})
                QVERIFY2(!body.contains(value), value);
            QVERIFY(!body.contains(directory.path().toUtf8()));
        }
        {
            Database other(directory.filePath("other.db"));
            ActivityHistory other_library(settings, other.path());
            QVERIFY(!other_library.failed());
            QCOMPARE(other_library.status(), ActivityHistory::mode::off);
            QVERIFY(other_library.periods().isEmpty());
            ActivityHistory other_profile(directory.filePath("different.ini"), library);
            QCOMPARE(other_profile.status(), ActivityHistory::mode::off);
            QVERIFY(other_profile.periods().isEmpty());
        }
        {
            ActivityHistory second(settings, library);
            QCOMPARE(second.status(), ActivityHistory::mode::recording);
            second.set_catalog({program, editor});
            sample.processes.append({{4, 5}, "Browser", program});
            second.append(sample, 3000, 1000);
            QCOMPARE(second.observed(program).starts, 1);
            QCOMPARE(second.periods().size(), 2);
            QVERIFY(second.set_excluded(program, true));
            QVERIFY(second.excluded(program));
            QCOMPARE(second.observed(program).starts, 0);
            second.append(sample, 4000, 2000);
            sample.processes.append({{5, 6}, "Browser", program});
            sample.processes.append({{6, 7}, "Editor", editor});
            second.append(sample, 5000, 3000);
            QCOMPARE(second.observed(program).starts, 0);
            QCOMPARE(second.observed(editor).starts, 2);
            QVERIFY(second.set_mode(ActivityHistory::mode::paused));
            second.append(sample, 6000, 4000);
            QCOMPARE(second.periods().back().end_ms, 5000);
        }
        {
            ActivityHistory third(settings, library);
            third.set_catalog({program, editor});
            QCOMPARE(third.status(), ActivityHistory::mode::paused);
            QVERIFY(third.excluded(program));
            QCOMPARE(third.observed(editor).starts, 2);
            QVERIFY(third.set_mode(ActivityHistory::mode::recording));
            third.append(sample, 7000, 1000);
            sample.processes.append({{7, 8}, "Editor", editor});
            third.append(sample, 8000, 2000);
            QCOMPARE(third.observed(editor).starts, 3);
            // A queued background write must not bring back cleared data.
            QVERIFY(third.clear());
            QVERIFY(third.periods().isEmpty());
        }
        ActivityHistory cleared(settings, library);
        cleared.set_catalog({program, editor});
        QVERIFY(cleared.periods().isEmpty());
        QCOMPARE(cleared.observed(editor).starts, 0);
        QVERIFY(cleared.excluded(program));
        QVERIFY(cleared.set_excluded(program, false));
        QVERIFY(!cleared.excluded(program));
        QVERIFY(cleared.set_mode(ActivityHistory::mode::off));
        cleared.append(sample, 9000, 1000);
        QVERIFY(cleared.periods().isEmpty());
    }

    void observations_do_not_follow_a_replacement_database() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto settings = directory.filePath("settings.ini");
        const auto library = directory.filePath("catalog.db");
        const auto replacement = directory.filePath("replacement.db");
        const auto program = QCoreApplication::applicationFilePath();
        auto sample = snapshot(1);
        {
            Database database(library);
            ActivityHistory history(settings, library);
            history.set_catalog({program});
            QVERIFY(history.set_mode(ActivityHistory::mode::recording));
            history.append(sample, 1000, 1000);
            sample.processes.append({{5, 200}, "Editor", program});
            history.append(sample, 2000, 2000);
            QCOMPARE(history.observed(program).starts, 1);
            app_record record;
            record.name = "Editor";
            record.path = program;
            const auto id = database.save_application(record);
            database.record_launch(id);
            database.complete_first_run();
        }
        {
            Database reopened(library);
            QCOMPARE(reopened.read().applications.first().launch_count, 1);
            ActivityHistory history(settings, library);
            QCOMPARE(history.status(), ActivityHistory::mode::recording);
            QCOMPARE(history.observed(program).starts, 1);
        }
        QSettings local(settings, QSettings::IniFormat);
        const auto grants = local.allKeys().filter("/recording");
        QCOMPARE(grants.size(), 1);
        local.remove(grants.first());
        local.sync();
        {
            ActivityHistory history(settings, library);
            QCOMPARE(history.status(), ActivityHistory::mode::off);
            QCOMPARE(history.observed(program).starts, 1);
            QVERIFY(history.set_mode(ActivityHistory::mode::recording));
        }
        {
            Database fresh(replacement);
            fresh.complete_first_run();
        }
        const auto recovery = Database::restore_backup(replacement, library);
        QVERIFY(!recovery.isEmpty());
        {
            ActivityHistory restored(settings, library);
            QVERIFY(!restored.failed());
            QCOMPARE(restored.status(), ActivityHistory::mode::off);
            QVERIFY(restored.periods().isEmpty());
            QCOMPARE(restored.observed(program).starts, 0);
            QVERIFY(restored.set_mode(ActivityHistory::mode::recording));
            restored.append(sample, 3000, 0);
        }
        QVERIFY(QFile::rename(library, library + ".replacement"));
        QVERIFY(QFile::rename(QDir(recovery).filePath("previous.db"), library));
        ActivityHistory original(settings, library);
        QCOMPARE(original.observed(program).starts, 1);
        QCOMPARE(original.periods().first().begin_ms, 1000);
        QVERIFY(profile_settings::read(settings).isEmpty());
    }

    void a_live_library_swap_stops_observations_and_preserves_old_totals() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto library = directory.filePath("catalog.db");
        const auto saved = directory.filePath("saved.db");
        const auto settings = directory.filePath("settings.ini");
        const auto program = directory.filePath("browser");
        {
            ActivityHistory missing(settings, library);
            QVERIFY(!missing.library_available());
            QVERIFY(!missing.set_mode(ActivityHistory::mode::recording));
            QVERIFY(!missing.clear());
        }
        {
            Database database(library);
            database.complete_first_run();
        }
        {
            ActivityHistory first(settings, library);
            first.set_catalog({program});
            QVERIFY(first.set_mode(ActivityHistory::mode::recording));
            auto sample = snapshot(1);
            first.append(sample, 1000, 1000);
            sample.processes.append({{5, 200}, "Browser", program});
            first.append(sample, 2000, 2000);
            QCOMPARE(first.observed(program).starts, 1);
            QVERIFY(QFile::rename(library, saved));
            Database replacement(library);
            sample.processes.append({{6, 250}, "Browser", program});
            first.append(sample, 3000, 3000);
            QCOMPARE(first.status(), ActivityHistory::mode::off);
            QVERIFY(!first.library_available());
            QCOMPARE(first.observed(program).starts, 1);
            QVERIFY(!first.set_mode(ActivityHistory::mode::recording));
            ActivityHistory other(settings, library);
            QCOMPARE(other.status(), ActivityHistory::mode::off);
            QCOMPARE(other.observed(program).starts, 0);
        }
        QVERIFY(QFile::rename(library, library + ".replacement"));
        QVERIFY(QFile::rename(saved, library));
        ActivityHistory original(settings, library);
        QVERIFY(original.library_available());
        QCOMPARE(original.status(), ActivityHistory::mode::off);
        QCOMPARE(original.observed(program).starts, 1);
        QCOMPARE(original.periods().last().end_ms, 2000);
    }

    void legacy_observations_require_fresh_consent_without_losing_counts() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        Database database(directory.filePath("library.db"));
        QSettings local(directory.filePath("settings.ini"), QSettings::IniFormat);
        const auto hash = [](const QByteArray &v) {
            return QString::fromLatin1(QCryptographicHash::hash(v, QCryptographicHash::Sha256).toHex());
        };
        const auto scope =
            hash(normalized_path(local.fileName()).toUtf8() + '\0' + normalized_path(database.path()).toUtf8());
        const auto token = QUuid::createUuid().toString(QUuid::WithoutBraces);
        local.setValue("observations/" + scope, token);
        local.setValue("observations/" + scope + "/recording", true);
        local.sync();
        const auto salt = profile_settings::profile_identity(local).toUtf8() + scope.toUtf8() + token.toUtf8();
        const auto program = directory.filePath("program");
        const auto excluded = directory.filePath("excluded");
        const QJsonObject old{
            {"format", 1},
            {"owner", hash(salt)},
            {"mode", "recording"},
            {"totals", QJsonObject{{hash(salt + normalized_path(program).toUtf8()), QJsonArray{2, 2000}}}},
            {"excluded", QJsonArray{hash(salt + normalized_path(excluded).toUtf8())}},
            {"periods", QJsonArray{QJsonValue(QJsonArray{1000, 2000})}}};
        QFile file(directory.filePath("activity-" + scope + ".json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        QVERIFY(file.write(QJsonDocument(old).toJson()) > 0);
        file.close();
        {
            ActivityHistory history(local.fileName(), database.path());
            QVERIFY(!history.failed());
            QCOMPARE(history.status(), ActivityHistory::mode::off);
            QCOMPARE(history.observed(program).starts, 2);
            QVERIFY(history.excluded(excluded));
            QVERIFY(history.set_mode(ActivityHistory::mode::recording));
        }
        ActivityHistory reopened(local.fileName(), database.path());
        QCOMPARE(reopened.status(), ActivityHistory::mode::recording);
        QCOMPARE(reopened.observed(program).starts, 2);
        QVERIFY(reopened.excluded(excluded));
    }

    void exclusions_do_not_interrupt_other_apps_or_count_a_known_child() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        Database database(directory.filePath("catalog.db"));
        const auto program = directory.filePath("browser");
        const auto editor = directory.filePath("editor");
        ActivityHistory history(directory.filePath("settings.ini"), database.path());
        history.set_catalog({program, editor});
        QVERIFY(history.set_mode(ActivityHistory::mode::recording));
        auto sample = snapshot(1);
        sample.birth_cutoff = 100;
        sample.processes = {{{2, 90}, "Browser", program}};
        history.append(sample, 1000, 1000);
        sample.birth_cutoff = 140;
        sample.processes = {{{2, 90}, "Restricted", {}}, {{3, 110}, "Browser", program, 2}};
        history.append(sample, 2000, 2000);
        QCOMPARE(history.observed(program).starts, 0);
        sample.birth_cutoff = 160;
        sample.processes = {{{2, 0}, "Restricted", {}}, {{4, 150}, "Browser", program, 2}};
        history.append(sample, 3000, 3000);
        QCOMPARE(history.observed(program).starts, 0);
        QVERIFY(history.set_excluded(program, true));
        sample.birth_cutoff = 180;
        sample.processes = {{{5, 170}, "Editor", editor}};
        history.append(sample, 4000, 4000);
        QCOMPARE(history.observed(editor).starts, 1);
        QVERIFY(history.set_excluded(program, false));
        sample.birth_cutoff = 200;
        sample.processes = {{{6, 185}, "Browser", program}, {{7, 190}, "Editor", editor}};
        history.append(sample, 5000, 5000);
        QCOMPARE(history.observed(editor).starts, 2);
        QCOMPARE(history.observed(program).starts, 0);
        sample.birth_cutoff = 220;
        sample.processes.append({{8, 205}, "Browser", program});
        history.append(sample, 6000, 6000);
        QCOMPARE(history.observed(program).starts, 1);
        QCOMPARE(history.periods().size(), 1);
    }

#ifdef Q_OS_LINUX
    void observations_share_aliases_and_ignore_unrelated_wrappers() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        Database database(directory.filePath("library.db"));
        const auto program = QFileInfo(QCoreApplication::applicationFilePath()).canonicalFilePath();
        const auto alias = directory.filePath("shortcut");
        QVERIFY(QFile::link(program, alias));
        QFile entry(directory.filePath("launch.desktop"));
        const auto command = [&](const QString &target) {
            if (!entry.open(QIODevice::WriteOnly | QIODevice::Truncate))
                return false;
            const auto data = QString("[Desktop Entry]\nType=Application\nName=Sample\nExec=%1\n").arg(target).toUtf8();
            const auto written = entry.write(data);
            entry.close();
            return written == data.size();
        };
        QVERIFY(command("env QA=1 \"" + alias + "\""));
        const auto record = Application::resolve_application(entry.fileName());
        QCOMPARE(QFileInfo(record.executable_path).fileName(), QString("env"));
        QCOMPARE(Application::observation_path(record), alias);
        ActivityHistory history(directory.filePath("settings.ini"), database.path());
        const auto paths = history.set_catalog({program, alias, Application::observation_path(record)});
        QCOMPARE(paths, QStringList({program, program, program}));
        QVERIFY(history.set_excluded(alias, true));
        QVERIFY(history.excluded(program));
        QVERIFY(history.set_mode(ActivityHistory::mode::recording));
        auto sample = snapshot(1);
        history.append(sample, 1000, 1000);
        sample.processes.append({{5, 200}, "Sample", program});
        history.append(sample, 2000, 2000);
        QCOMPARE(history.observed(program).starts, 0);
        QVERIFY(history.set_excluded(program, false));
        QVERIFY(!history.excluded(alias));
        history.append(sample, 3000, 3000);
        sample.processes.append({{6, 210}, "Sample", program});
        sample.processes.append({{7, 220}, "Unrelated", record.executable_path});
        history.append(sample, 4000, 4000);
        QCOMPARE(history.observed(program).starts, 1);
        QCOMPARE(history.observed(alias).starts, 1);
        QCOMPARE(history.observed(record.executable_path).starts, 0);
        QVERIFY(command("env -S ambiguous-command"));
        QVERIFY(Application::observation_path(record).isEmpty());
        QVERIFY(command("env QA=1 /bin/sh other-script"));
        QVERIFY(Application::observation_path(record).isEmpty());
        const auto wrapper = directory.filePath("runtime");
        QVERIFY(QFile::link("/bin/sh", wrapper));
        QVERIFY(command("env QA=1 \"" + wrapper + "\" other-script"));
        QVERIFY(Application::observation_path(record).isEmpty());
    }
#endif

    void observations_handle_a_large_catalog_and_process_birth() {
        QTemporaryDir directory(QDir::current().filePath("observation-XXXXXX"));
        QVERIFY(directory.isValid());
        const auto path = directory.filePath("library-application");
        QStringList catalog{path};
        auto synthetic = snapshot(1);
        for (int i = 0; i < 10000; ++i) {
            const auto app = directory.filePath(QString("program-%1").arg(i));
            catalog.append(app);
            if (i < 1000)
                synthetic.processes.append({{quint32(i + 100), quint64(i + 200)}, "App", app});
        }
        Database database(directory.filePath("library.db"));
        ActivityHistory history(directory.filePath("settings.ini"), database.path());
        history.set_catalog(catalog);
        QVERIFY(history.set_mode(ActivityHistory::mode::recording));
        QElapsedTimer timer;
        timer.start();
        for (int i = 1; i <= 20; ++i)
            history.append(synthetic, 1000 * i, 1000 * i);
        qInfo("20 readings of 1,000 processes against 10,001 library paths: %lld ms",
              static_cast<long long>(timer.elapsed()));
        QCOMPARE(history.observed(catalog.back()).starts, 0);
        history.suspend();
        auto initial = snapshot(22);
        initial.birth_cutoff = 100;
        history.append(initial, 22000, 22000);
        auto next = snapshot(24);
        next.birth_cutoff = 200;
        next.processes.append({{42, 150}, "Fixture", path, 1});
        history.append(next, 24000, 24000);
        QCOMPARE(history.observed(path).starts, 1);
        history.append(next, 26000, 26000);
        QCOMPARE(history.observed(path).starts, 1);
    }

    void observations_do_not_restore_a_stale_writers_consent() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto settings = directory.filePath("settings.ini");
        const auto library = directory.filePath("catalog.db");
        Database database(library);
        {
            ActivityHistory first(settings, library);
            ActivityHistory second(settings, library);
            QVERIFY(first.set_mode(ActivityHistory::mode::recording));
            first.append(snapshot(1), 1000, 1000);
            QVERIFY(!second.set_mode(ActivityHistory::mode::recording));
            ActivityHistory racing(settings, library);
            QCOMPARE(racing.status(), ActivityHistory::mode::off);
            QVERIFY(racing.in_use());
            QVERIFY(!racing.clear());
            QVERIFY(first.set_mode(ActivityHistory::mode::paused));
        }
        ActivityHistory restored(settings, library);
        QCOMPARE(restored.status(), ActivityHistory::mode::paused);
        QCOMPARE(restored.periods().size(), 1);
    }

    void failed_observation_changes_do_not_restart_recording_data() {
        QTest::addColumn<QString>("action");
        QTest::addColumn<QString>("checkpoint");
        for (const auto *action : {"pause", "off", "exclude", "clear"}) {
            QTest::newRow(action) << QString::fromLatin1(action) << QString{};
            QTest::addRow("pending-checkpoint-%s", action) << QString::fromLatin1(action) << QString("pending");
            QTest::addRow("reported-checkpoint-%s", action) << QString::fromLatin1(action) << QString("reported");
        }
    }

    void failed_observation_changes_do_not_restart_recording() {
        QFETCH(QString, action);
        QFETCH(QString, checkpoint);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto settings = directory.filePath("settings.ini");
        const auto library = directory.filePath("catalog.db");
        Database database(library);
        {
            ActivityHistory first(settings, library);
            const auto program = directory.filePath("program");
            first.set_catalog({program});
            QVERIFY(first.set_mode(ActivityHistory::mode::recording));
            const auto paths = QDir(directory.path()).entryList({"activity-*.json"}, QDir::Files);
            QCOMPARE(paths.size(), 1);
            const auto path = directory.filePath(paths.front());
            // Make only the history file unavailable. The local permission can still be revoked.
            QVERIFY(QFile::rename(path, path + ".saved"));
            QVERIFY(QDir().mkdir(path));
            if (!checkpoint.isEmpty()) {
                // The first sample schedules a checkpoint. The next edit must drain
                // that failed write before the next poll can report its error.
                first.append(snapshot(1), 1000, 1000);
                QCOMPARE(first.status(), ActivityHistory::mode::recording);
                QCOMPARE(first.periods().size(), 1);
                if (checkpoint == "reported") {
                    // A poll can discover the error while a confirmation is open.
                    QTRY_VERIFY((first.append(snapshot(2), 2000, 2000), first.failed()));
                    QCOMPARE(first.status(), ActivityHistory::mode::off);
                }
            }
            if (action == "pause")
                QVERIFY(!first.set_mode(ActivityHistory::mode::paused));
            else if (action == "off")
                QVERIFY(!first.set_mode(ActivityHistory::mode::off));
            else if (action == "exclude")
                QVERIFY(!first.set_excluded(program, true));
            else
                QVERIFY(!first.clear());
            QVERIFY(QDir().rmdir(path));
            QVERIFY(QFile::rename(path + ".saved", path));
        }
        ActivityHistory recovered(settings, library);
        QVERIFY(!recovered.failed());
        QVERIFY(recovered.status() != ActivityHistory::mode::recording);
        QVERIFY(recovered.set_mode(ActivityHistory::mode::recording));
    }

    void reused_parent_pid_does_not_duplicate_a_child_start() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto program = directory.filePath("browser");
        Database database(directory.filePath("catalog.db"));
        ActivityHistory history(directory.filePath("settings.ini"), database.path());
        history.set_catalog({program});
        QVERIFY(history.set_mode(ActivityHistory::mode::recording));
        auto sample = snapshot(1);
        sample.birth_cutoff = 200;
        sample.processes = {{{4, 195}, "Browser", program}};
        history.append(sample, 1000, 1000);
        sample.birth_cutoff = 250;
        sample.processes = {{{4, 230}, "Other", "/other"}, {{5, 210}, "Child", program, 4}};
        history.append(sample, 2000, 2000);
        QCOMPARE(history.observed(program).starts, 0);
    }

    void first_run_needs_new_consent_even_after_skipping_the_tour() {
        fixture test;
        const auto settings = test.directory.filePath("settings.ini");
        const auto program = test.directory.filePath("example");
        // Recreate the state after an external in-place reset. The file identity
        // still matches a prior grant, but the library is back at first run.
        QVERIFY(test.db.is_first_run());
        {
            ActivityHistory previous(settings, test.path);
            previous.set_catalog({program});
            QVERIFY(previous.set_mode(ActivityHistory::mode::recording));
            auto sample = snapshot(1);
            previous.append(sample, 1000, 1000);
            sample.processes.append({{5, 200}, "Example", program});
            previous.append(sample, 2000, 2000);
            QCOMPARE(previous.observed(program).starts, 1);
        }
        {
            DesktopService service(nullptr, test.directory.path(), test.path, {}, fixture::isolated_environment());
            install_fixture_monitor(service);
            SystemMonitor::for_service(service);
            QTRY_VERIFY(service.is_ready());
            QVERIFY(service.is_first_run());
            // These are the two operations performed when dismissing the tour.
            service.complete_first_run();
            service.complete_onboarding();
            QTRY_VERIFY(!test.db.is_first_run());
            emit service.catalog_changed();
            // The test only needs the library, never the regular startup scan.
            service.settings.setValue("onboarding/completed", false);
        }
        {
            ActivityHistory after_skip(settings, test.path);
            QCOMPARE(after_skip.status(), ActivityHistory::mode::off);
            QCOMPARE(after_skip.periods().size(), 1);
            QCOMPARE(after_skip.observed(program).starts, 1);
        }
        for (int launch = 0; launch < 2; ++launch) {
            DesktopService service(nullptr, test.directory.path(), test.path, {}, fixture::isolated_environment());
            install_fixture_monitor(service);
            auto &monitor = SystemMonitor::for_service(service);
            QTRY_VERIFY(service.is_ready());
            QVERIFY(!service.is_first_run());
            auto *panel = monitor.create_page(&test.main);
            test.main.setCentralWidget(panel);
            test.main.resize(900, 650);
            test.main.show();
            auto *manage = panel->findChild<QPushButton *>("monitor_observations");
            auto *toggle = panel->findChild<QPushButton *>("observation_toggle");
            auto *pause = panel->findChild<QPushButton *>("observation_pause");
            auto *periods = panel->findChild<QTreeWidget *>("observation_periods");
            QVERIFY(manage && toggle && pause && periods);
            manage->click();
            QTRY_VERIFY(toggle->isVisible());
            if (!launch) {
                QVERIFY(!pause->isVisible());
                toggle->click();
            }
            QTRY_VERIFY(pause->isVisible());
            QTRY_COMPARE_WITH_TIMEOUT(periods->topLevelItemCount(), 2 + launch, 6000);
        }
        ActivityHistory resumed(settings, test.path);
        QCOMPARE(resumed.status(), ActivityHistory::mode::recording);
        QCOMPARE(resumed.observed(program).starts, 1);
    }

    void observation_panel_respects_profile_lock_and_separates_chart_history() {
        fixture test;
        DesktopService service(nullptr, test.directory.path(), test.path, {}, fixture::isolated_environment());
        install_fixture_monitor(service);
        QTRY_VERIFY(service.is_ready());
        app_record record;
        record.id = 1;
        record.name = "An application";
        record.path = QCoreApplication::applicationFilePath();
        auto alias = record;
        alias.id = 2;
        alias.name = "Another shortcut";
        service.model.replace({record, alias});
        auto &monitor = SystemMonitor::for_service(service);
        QVERIFY(!monitor.visible_filter());
        auto *panel = monitor.create_page(&test.main);
        test.main.setCentralWidget(panel);
        test.main.resize(900, 650);
        test.main.show();
        auto *manage = panel->findChild<QPushButton *>("monitor_observations");
        auto *toggle = panel->findChild<QPushButton *>("observation_toggle");
        auto *pause = panel->findChild<QPushButton *>("observation_pause");
        auto *clear = panel->findChild<QPushButton *>("observation_clear");
        auto *exclude = panel->findChild<QPushButton *>("observation_exclude");
        auto *apps = panel->findChild<QTreeWidget *>("observation_apps");
        auto *periods = panel->findChild<QTreeWidget *>("observation_periods");
        QVERIFY(manage && toggle && pause && clear && exclude && apps && periods);
        manage->click();
        QTRY_VERIFY(toggle->isVisible());
        QCOMPARE(monitor.visible_filter(), panel->findChild<QLineEdit *>("observation_filter"));
        periods->setFocus();
        QTRY_VERIFY(periods->hasFocus());
        QTest::keyClick(periods, Qt::Key_Tab);
        QTRY_VERIFY(manage->hasFocus());
        QTRY_VERIFY(!manage->visibleRegion().isEmpty());
        QTRY_COMPARE(apps->topLevelItemCount(), 1);
        monitor.visible_filter()->setText(alias.name);
        QCOMPARE(apps->topLevelItemCount(), 1);
        QCOMPARE(apps->topLevelItem(0)->text(0), alias.name);
        monitor.visible_filter()->clear();
        QVERIFY(!pause->isVisible());
        QCOMPARE(periods->topLevelItemCount(), 0);
        QVERIFY(QDir(test.directory.path()).entryList({"activity-*.json"}, QDir::Files).isEmpty());
        service.settings.setProperty("profile_locked", true);
        emit service.profile_state_changed();
        QVERIFY(!toggle->isEnabled());
        service.settings.setProperty("profile_locked", false);
        emit service.profile_state_changed();
        QVERIFY(toggle->isEnabled());
        apps->setCurrentItem(apps->topLevelItem(0));
        QVERIFY(exclude->isEnabled());
        exclude->click();
        QVERIFY(apps->topLevelItem(0)->text(1) != "0");
        exclude->click();
        QCOMPARE(apps->topLevelItem(0)->text(1), QString("0"));
        toggle->click();
        // This profile has not completed the tour. A grant made in this session
        // must survive both catalog and profile updates.
        QVERIFY(service.is_first_run());
        emit service.catalog_changed();
        emit service.profile_state_changed();
        QVERIFY(pause->isVisible());
        QTRY_COMPARE_WITH_TIMEOUT(periods->topLevelItemCount(), 1, 6000);
        QCOMPARE(monitor.history(0, 10).value("total").toInt(), 0);
        QVERIFY(!monitor.summary().value("available").toBool());
        pause->click();
        pause->click();
        QTRY_COMPARE_WITH_TIMEOUT(periods->topLevelItemCount(), 2, 6000);
        pause->click();
        QTimer::singleShot(0, [] {
            if (auto *dialog = qobject_cast<QMessageBox *>(QApplication::activeModalWidget()))
                dialog->done(QMessageBox::Yes);
        });
        clear->click();
        QCOMPARE(periods->topLevelItemCount(), 0);
        toggle->click();
        QVERIFY(!pause->isVisible());
        manage->click();
        QTRY_VERIFY(panel->findChild<QTreeWidget *>("monitor_table")->isVisible());
        QCOMPARE(monitor.visible_filter(), panel->findChild<QLineEdit *>("monitor_filter"));
        test.main.hide();
        QVERIFY(!monitor.visible_filter());
        QVERIFY(!monitor.set_history_minutes(-1));
    }

    void power_uses_matching_package_counters() {
        UsageHistory buffer;
        QVERIFY(buffer.set_retention(5));
        auto reading = snapshot(1);
        reading.packages = {{"CPU0", {100, 10000000}}, {"CPU1", {80}}};
        buffer.append(reading, 1000, 1000);
        QCOMPARE(buffer.current().cpu_watts, -1.0);
        reading.packages = {{"CPU0", {130, 20000000}}, {"CPU1", {120}}};
        buffer.append(reading, 3000, 3000);
        QCOMPARE(buffer.current().cpu_watts, 50.0);
        buffer.append(reading, 5000, 5000);
        QCOMPARE(buffer.current().cpu_watts, -1.0);
        reading.packages["CPU0"] = {1, 60000000};
        buffer.append(reading, 7000, 7000);
        QCOMPARE(buffer.current().cpu_watts, -1.0);
        reading.packages.remove("CPU0");
        buffer.append(reading, 9000, 9000);
        QCOMPARE(buffer.current().cpu_watts, -1.0);
        reading.packages["CPU1"] = {200};
        buffer.append(reading, 20000, 20000);
        QCOMPARE(buffer.current().cpu_watts, -1.0);
        buffer.disable_metrics(false, true);
        for (const auto &frame : buffer.frames())
            QCOMPARE(frame.cpu_watts, -1.0);
        buffer.append(reading, 21000, 21000);
        QCOMPARE(buffer.current().cpu_watts, -1.0);
    }

    void grouped_once_per_process() {
        UsageHistory buffer;
        auto first = snapshot(1);
        first.processes.append(first.processes.first());
        buffer.append(first, 1000, 1000);
        QCOMPARE(buffer.current().apps.size(), 2);
        QCOMPARE(buffer.current().apps[0].members.size(), 2);
        QCOMPARE(buffer.current().apps[0].memory_bytes, 70);
        QCOMPARE(buffer.current().apps[0].cpu_percent, -1.0);
        QCOMPARE(buffer.current().cpu_percent, -1.0);
        QCOMPARE(buffer.frames().size(), 0u);
        auto next = snapshot(3);
        next.processes.append(next.processes.first());
        buffer.append(next, 3000, 3000);
        QCOMPARE(buffer.current().apps[0].cpu_percent, 37.5);
        QCOMPARE(buffer.current().apps[1].cpu_percent, 0.0);
        QCOMPARE(buffer.current().cpu_percent, 75.0);
        QCOMPARE(buffer.current().process_count, 3);
        QCOMPARE(buffer.frames().size(), 0u);
    }

    void gaps_and_pid_reuse() {
        UsageHistory buffer;
        buffer.set_retention(5);
        buffer.append(snapshot(1), 1000, 1000);
        auto recycled = snapshot(3);
        recycled.processes[0].sample.start_time = 160;
        recycled.processes[1].sample.memory_bytes = -1;
        buffer.append(recycled, 3000, 3000);
        QCOMPARE(buffer.current().apps[0].cpu_percent, -1.0);
        QCOMPARE(buffer.current().apps[0].memory_bytes, -1);
        buffer.append(snapshot(25), 25000, 25000);
        QVERIFY(buffer.current().gap);
        QCOMPARE(buffer.current().cpu_percent, -1.0);
        QCOMPARE(buffer.current().apps[1].cpu_percent, -1.0);
        buffer.append(snapshot(27), 27000, 27000);
        QCOMPARE(buffer.current().cpu_percent, 75.0);
        buffer.append(snapshot(29), 61000, 29000);
        QVERIFY(buffer.current().gap);
        QCOMPARE(buffer.current().cpu_percent, -1.0);
        buffer.append(snapshot(30), 52000, 30000);
        QVERIFY(buffer.current().gap);
        QCOMPARE(buffer.frames().size(), 1u);
    }

    void retention_is_independent_of_live_readings() {
        UsageHistory buffer;
        QVERIFY(!buffer.set_retention(9999));
        QVERIFY(buffer.set_retention(15));
        for (int i = 1; i <= 350; ++i)
            buffer.append(snapshot(i), i * 1000, i * 1000);
        QCOMPARE(buffer.frames().size(), 350u);
        QVERIFY(buffer.set_retention(5));
        QVERIFY(buffer.frames().front().timestamp_ms >= 50000);
        const auto retained = buffer.frames().size();
        QVERIFY(buffer.set_retention(60));
        QCOMPARE(buffer.frames().size(), retained);
        buffer.append(snapshot(351), 351000, 351000, {"workspace"});
        QCOMPARE(buffer.frames().back().launches, QStringList{"workspace"});
        QVERIFY(buffer.set_retention(0));
        QVERIFY(buffer.frames().empty());
        buffer.append(snapshot(352), 352000, 352000);
        QCOMPARE(buffer.current().cpu_percent, 75.0);
        QCOMPARE(buffer.current().memory_bytes, 900);
        QVERIFY(buffer.frames().empty());
    }

    void bounded_history_preserves_independent_switches() {
        UsageHistory buffer;
        QVERIFY(buffer.set_retention(60));
        for (int i = 1; i < 1650; ++i)
            buffer.append(snapshot(i), i * 1000, i * 1000);
        QVERIFY(buffer.frames().size() <= UsageHistory::max_samples);
        QVERIFY(buffer.storage_bytes() <= UsageHistory::max_bytes);
        const auto previous = buffer.frames().size();
        buffer.disable_metrics(false, true);
        QCOMPARE(buffer.frames().size(), previous);
        QCOMPARE(buffer.frames().back().cpu_percent, -1.0);
        QCOMPARE(buffer.frames().back().apps[0].cpu_percent, -1.0);
        QCOMPARE(buffer.frames().back().memory_bytes, 900);
        QCOMPARE(buffer.frames().back().apps[0].memory_bytes, 70);
        buffer.append(snapshot(1650), 1650000, 1650000);
        QCOMPARE(buffer.current().cpu_percent, -1.0);
        buffer.append(snapshot(1651), 1651000, 1651000);
        buffer.disable_metrics(true, false);
        QCOMPARE(buffer.current().cpu_percent, 75.0);
        QCOMPARE(buffer.frames().back().memory_bytes, -1);
        QCOMPARE(buffer.frames().back().apps[0].memory_bytes, -1);
        buffer.set_retention(0);
        QCOMPARE(buffer.storage_bytes(), 0);
    }

    void charts_follow_history_and_metric_switches() {
        UsageHistory buffer;
        QVERIFY(buffer.set_retention(5));
        UsageCharts charts(UsageCharts::scope::system);
        charts.resize(860, 180);
        auto *cpu = charts.findChild<QAbstractButton *>("monitor_cpu_chart");
        auto *memory = charts.findChild<QAbstractButton *>("monitor_memory_chart");
        auto *power = charts.findChild<QAbstractButton *>("monitor_power_chart");
        QVERIFY(cpu && memory && power);
        auto sample = snapshot(1);
        sample.packages.insert("CPU", {0});
        buffer.append(sample, 1000, 1000);
        charts.set_system(buffer, 0, true, true, true);
        QVERIFY(cpu->isVisible() && memory->isVisible() && !power->isVisible());
        sample = snapshot(3);
        sample.packages.insert("CPU", {64});
        buffer.append(sample, 3000, 3000);
        charts.set_system(buffer, 0, true, true, true);
        QVERIFY(power->isVisible());
        QVERIFY(power->accessibleName().contains(QLocale().toString(32.0, 'f', 1)));
        QTest::keyClick(power, Qt::Key_Space);
        QVERIFY(power->isChecked() && !cpu->isVisible() && !memory->isVisible());
        charts.set_system(buffer, 1000, true, true, true);
        QVERIFY(power->accessibleName().contains(QStringLiteral("—")));
        buffer.disable_metrics(false, true);
        charts.set_system(buffer, 0, true, false, true);
        QVERIFY(!power->isChecked() && !power->isVisible() && !cpu->isVisible() && memory->isVisible());
        charts.set_system(buffer, 0, true, false, false);
        QVERIFY(!charts.isVisible());
    }

    void system_charts_wrap_and_follow_keyboard_focus() {
        fixture test;
        DesktopService service(nullptr, test.directory.path(), test.path, {}, fixture::isolated_environment());
        install_fixture_monitor(service);
        QTRY_VERIFY(service.is_ready());
        service.settings.setValue("appearance/text_scale", 130);
        appearance::apply(service.settings);
        auto *panel = SystemMonitor::for_service(service).create_page(&test.main);
        test.main.setCentralWidget(panel);
        test.main.resize(383, 518);
        test.main.show();
        auto *cpu = panel->findChild<QAbstractButton *>("monitor_cpu_chart");
        auto *memory = panel->findChild<QAbstractButton *>("monitor_memory_chart");
        QVERIFY(cpu && memory);
        auto *charts = cpu->parentWidget();
        QTRY_VERIFY(memory->y() > cpu->geometry().bottom());
        QTRY_VERIFY(charts->rect().contains(memory->geometry()));
        cpu->setFocus();
        QTRY_VERIFY(cpu->hasFocus() && !cpu->visibleRegion().isEmpty());
        QTest::keyClick(cpu, Qt::Key_Tab);
        QTRY_VERIFY(memory->hasFocus() && !memory->visibleRegion().isEmpty());
        QTest::keyClick(memory, Qt::Key_Space);
        QTRY_VERIFY(memory->isChecked() && !cpu->isVisible());
        QTRY_COMPARE(memory->height(), memory->sizeHint().height());
        QTRY_VERIFY(charts->rect().contains(memory->geometry()) && !memory->visibleRegion().isEmpty());
        QTest::keyClick(memory, Qt::Key_Space);
        QTRY_VERIFY(!memory->isChecked() && cpu->isVisible());
        QTest::keyClick(memory, Qt::Key_Backtab, Qt::ShiftModifier);
        QTRY_VERIFY(cpu->hasFocus() && !cpu->visibleRegion().isEmpty());
        test.main.resize(1200, 800);
        QTRY_COMPARE(memory->y(), cpu->y());
        QTRY_COMPARE(charts->height(), cpu->sizeHint().height());
        QVERIFY(charts->rect().contains(memory->geometry()));
        QVERIFY(!cpu->geometry().intersects(memory->geometry()));
    }

    void running_library_rows_follow_usage_selection_and_scope() {
        fixture test;
        DesktopService service(nullptr, test.directory.path(), test.path, {}, fixture::isolated_environment());
        install_fixture_monitor(service);
        QTRY_VERIFY(service.is_ready());
        app_record studio;
        studio.id = 1;
        studio.name = "Studio";
        studio.path = QCoreApplication::applicationFilePath();
        studio.running = true;
        studio.favorite = true;
        studio.tags = {"design"};
        studio.cpu_percent = 15.0;
        studio.memory_bytes = 1024 * 1024;
        auto player = studio;
        player.id = 2;
        player.name = "Player";
        player.favorite = false;
        player.tags = {"music"};
        player.cpu_percent = 7.0;
        player.memory_bytes *= 3;
        auto stopped = studio;
        stopped.id = 3;
        stopped.name = "Stopped";
        stopped.running = false;
        service.model.replace({studio, player, stopped});
        auto &monitor = SystemMonitor::for_service(service);
        auto *panel = monitor.create_page(&test.main);
        test.main.setCentralWidget(panel);
        test.main.resize(1100, 780);
        test.main.show();
        auto *library = panel->findChild<QPushButton *>("monitor_library");
        auto *processes = panel->findChild<QPushButton *>("monitor_processes");
        auto *apps = panel->findChild<QTreeWidget *>("monitor_applications");
        auto *table = panel->findChild<QTreeWidget *>("monitor_table");
        auto *timeline = panel->findChild<QSlider *>();
        QVERIFY(library && processes && apps && table && timeline);
        QTRY_VERIFY(monitor.showing_applications() && library->isChecked() && apps->isVisible());
        QVERIFY(!table->isVisible());
        QCOMPARE(apps->topLevelItemCount(), 2);
        QCOMPARE(apps->columnCount(), 4);
        auto *first = apps->topLevelItem(0);
        QCOMPARE(first->text(0), studio.name);
        QVERIFY(!first->icon(0).isNull());
        QVERIFY(first->data(0, LibraryModel::favorite_role).toBool());
        QCOMPARE(first->data(1, LibraryModel::tags_role).toStringList(), studio.tags);
        QCOMPARE(first->text(2), QLocale().toString(studio.cpu_percent, 'f', 1) + '%');
        QCOMPARE(first->text(3), QLocale().formattedDataSize(studio.memory_bytes, 1));
        test.main.resize(410, 650);
        QTRY_VERIFY(apps->isColumnHidden(1));
        QVERIFY(apps->columnWidth(0) >= apps->fontMetrics().height() * 13);
        test.main.resize(1100, 780);
        QTRY_VERIFY(!apps->isColumnHidden(1));
        QCOMPARE(service.selection(), studio.id);
        apps->setCurrentItem(apps->topLevelItem(1));
        QCOMPARE(service.selection(), player.id);
        player.cpu_percent = 31.0;
        service.model.update_state({player});
        QCOMPARE(apps->topLevelItem(0)->text(0), player.name);
        QCOMPARE(apps->currentItem(), apps->topLevelItem(0));
        QCOMPARE(service.selections(), QVector<qint64>{player.id});
        monitor.visible_filter()->setText("#design");
        QCOMPARE(apps->topLevelItemCount(), 1);
        QCOMPARE(service.selection(), studio.id);
        monitor.visible_filter()->setText("#missing");
        QCOMPARE(apps->topLevelItemCount(), 0);
        QCOMPARE(service.selection(), 0);
        monitor.visible_filter()->clear();
        processes->click();
        QVERIFY(!monitor.showing_applications() && table->isVisible() && !apps->isVisible());
        library->click();
        QVERIFY(monitor.showing_applications() && !table->isVisible());
        service.settings.setValue("monitoring/cpu", false);
        emit service.appearance_changed();
        QVERIFY(apps->isColumnHidden(2) && !apps->isColumnHidden(3));
        QVERIFY(monitor.set_history_minutes(5));
        QTRY_VERIFY_WITH_TIMEOUT(timeline->maximum() > 0, 8000);
        timeline->setValue(0);
        QVERIFY(!monitor.showing_applications() && table->isVisible() && !library->isEnabled());
        timeline->setValue(timeline->maximum());
        QVERIFY(monitor.showing_applications() && library->isChecked());
        studio.running = false;
        player.running = false;
        service.model.update_state({studio, player});
        QVERIFY(!monitor.showing_applications() && table->isVisible() && !library->isEnabled());
        test.main.hide();
        QVERIFY(!monitor.showing_applications());
    }

    void running_star_updates_the_selected_library_record() {
        fixture test;
        auto environment = fixture::isolated_environment();
        environment.process_sampler = fixture_running_processes;
        DesktopService service(nullptr, test.directory.path(), test.path, {}, std::move(environment));
        install_fixture_monitor(service);
        QTRY_VERIFY(service.is_ready());
        app_record record;
        record.name = "Studio";
        record.path = QCoreApplication::applicationFilePath();
        QVERIFY(service.save_application(record));
        QTRY_COMPARE(service.model.rowCount(), 1);
        QTRY_VERIFY(service.model.at(0).running);
        auto &monitor = SystemMonitor::for_service(service);
        auto *panel = monitor.create_page(&test.main);
        test.main.setCentralWidget(panel);
        test.main.resize(960, 720);
        test.main.show();
        auto *apps = panel->findChild<QTreeWidget *>("monitor_applications");
        QVERIFY(apps);
        QTRY_VERIFY(apps->isVisible() && apps->currentItem());
        const auto id = service.model.at(0).id;
        QVERIFY(!service.model.at(0).favorite);
        const auto row = apps->visualItemRect(apps->currentItem());
        QTest::mouseClick(apps->viewport(), Qt::LeftButton, Qt::NoModifier,
                          QPoint(row.left() + appearance::scaled(service.settings, 20), row.center().y()));
        QTRY_VERIFY(service.model.at(0).favorite);
        QTRY_VERIFY(apps->currentItem() && apps->currentItem()->data(0, LibraryModel::favorite_role).toBool());
        QCOMPARE(service.selection(), id);
    }

    void empty_catalog_live_history_and_page() {
        fixture test;
        DesktopService service(nullptr, test.directory.path(), test.path, {}, fixture::isolated_environment());
        install_fixture_monitor(service, false);
        QTRY_VERIFY(service.is_ready());
        QVERIFY(service.catalog().applications.isEmpty());
        auto &monitor = SystemMonitor::for_service(service);
        QCOMPARE(&monitor, &SystemMonitor::for_service(service));
        QVERIFY(!monitor.summary().value("available").toBool());
        PluginPresentation presentation(&service);
        presentation.set_main_window(&test.main);
        auto *panel = monitor.create_page(&test.main);
        test.main.setCentralWidget(panel);
        test.main.resize(900, 650);
        QVERIFY(!panel->isWindow());
        QVERIFY(!monitor.summary().value("available").toBool());
        for (const auto &scheme : {"light", "dark"}) {
            service.settings.setValue("appearance/theme", scheme);
            appearance::apply(service.settings);
            test.main.show();
            QTRY_VERIFY(panel->isVisible());
            auto *cpu = panel->findChild<QAbstractButton *>("monitor_cpu_chart");
            auto *memory = panel->findChild<QAbstractButton *>("monitor_memory_chart");
            QVERIFY(cpu && cpu->isVisible() && memory && memory->isVisible());
            const auto original = panel->styleSheet();
            const QJsonObject colors{{"background", "#ffc0a0"},
                                     {"surface", "#ffc0a0"},
                                     {"text", "#000000"},
                                     {"accent", "#000000"},
                                     {"accentText", "#ffffff"}};
            const QJsonObject style{{"palette", colors}};
            const QJsonObject theme{{"palette", colors}, {"surfaces", QJsonObject{{"main", style}}}};
            QVERIFY(presentation.publish("test", "ui.themes.publish", {{"theme", theme}}).contains("result"));
            presentation.choose_theme("test");
            QTRY_VERIFY(panel->styleSheet() != original);
            QCOMPARE(PluginPresentation::widget_palette(*cpu).value("accent").toString(), "#000000");
            presentation.remove("test");
            QTRY_COMPARE(panel->styleSheet(), original);
            QVERIFY(PluginPresentation::widget_palette(*cpu).isEmpty());
            auto *tree = panel->findChild<QTreeWidget *>("monitor_table");
            QVERIFY(tree);
            QTRY_VERIFY(tree->topLevelItemCount() > 0);
            auto *filter = panel->findChild<QLineEdit *>("monitor_filter");
            QVERIFY(filter);
            filter->setText("system_monitor_test");
            QTRY_VERIFY(tree->topLevelItemCount() > 0);
            QVERIFY(tree->topLevelItem(0)->text(0).contains("system_monitor_test", Qt::CaseInsensitive));
            QVERIFY(!tree->topLevelItem(0)->text(0).contains(".exe", Qt::CaseInsensitive));
            QVERIFY(!tree->topLevelItem(0)->icon(0).isNull());
            QCOMPARE(monitor.history(0, 5).value("total").toInt(), 0);
            test.main.hide();
            QVERIFY(!monitor.summary().value("available").toBool());
            QCOMPARE(tree->topLevelItemCount(), 0);
        }
        QVERIFY(!monitor.set_history_minutes(-2));
        QVERIFY(monitor.set_history_minutes(5));
        emit service.workspace_runs().started(42);
        QTRY_VERIFY(monitor.history(0, 1).value("total").toInt() >= 2);
        const auto frame = monitor.history(0, 1).value("samples").toArray().first().toObject();
        QVERIFY(frame.value("launches").toArray().contains("workspace"));
        QVERIFY(!frame.contains("top_cpu"));
        QVERIFY(!frame.contains("top_memory"));
        const auto details = monitor.history(0, 1, true).value("samples").toArray().first().toObject();
        QVERIFY(!details.value("top_memory").toArray().isEmpty());
        QVERIFY(details.value("top_memory").toArray().size() <= 5);
        monitor.set_observing(true);
        QVERIFY(monitor.set_history_minutes(0));
        QVERIFY(monitor.summary().value("available").toBool());
        QCOMPARE(monitor.history(0, 10).value("total").toInt(), 0);
        QCOMPARE(service.settings.value("monitoring/history_minutes").toInt(), 0);
        service.settings.setValue("monitoring/cpu", false);
        emit service.appearance_changed();
        QTRY_VERIFY(monitor.summary().value("available").toBool());
        QVERIFY(monitor.summary().value("cpu_percent").isNull());
        QVERIFY(monitor.summary().value("memory_bytes").toDouble() > 0);
        monitor.set_observing(false);
    }

    void window_samples_require_the_same_image_and_expire_while_observing() {
        fixture test;
        DesktopService service(nullptr, test.directory.path(), test.path, {}, fixture::isolated_environment());
        QTRY_VERIFY(service.is_ready());
        const auto path = test.directory.filePath("program");
        auto backend = std::make_unique<FixtureWindows>();
        backend->target = {11, 42, 150, path, "Transient title", {}, false, false, false};
        std::atomic_bool same_image{false};
        std::atomic<qint64> elapsed{100};
        monitor_environment environment;
        environment.elapsed_ms = [&] { return elapsed.load(); };
        environment.sample_system = [&](bool, bool) {
            auto sample = snapshot(1);
            sample.processes = {{{42, 150}, "Program", same_image ? path : path + ".other"}};
            return sample;
        };
        environment.can_control = [](quint32, quint64, const QString &) { return true; };
        environment.terminate_one = [](quint32, quint64, const QString &) { return false; };
        SystemMonitor monitor(service, std::move(backend), std::move(environment));
        monitor.refresh(true);
        QTRY_VERIFY(monitor.running(0, 1, true).value("windows_ready").toBool());
        QVERIFY(first_window(monitor, true).isEmpty());
        auto *panel = monitor.create_page(&test.main);
        test.main.setCentralWidget(panel);
        test.main.show();
        auto *table = panel->findChild<QTreeWidget *>("monitor_table");
        auto *observations = panel->findChild<QPushButton *>("monitor_observations");
        auto *timer = monitor.findChild<QTimer *>("monitor_poll");
        QVERIFY(table && observations && timer);
        QTRY_COMPARE(table->topLevelItemCount(), 1);
        QCOMPARE(table->topLevelItem(0)->childCount(), 0);

        same_image = true;
        QVERIFY(QMetaObject::invokeMethod(timer, "timeout"));
        QTRY_COMPARE(table->topLevelItem(0)->childCount(), 1);
        QCOMPARE(table->topLevelItem(0)->child(0)->text(0), QString("Transient title"));
        const auto id = first_window(monitor, true).value("window_id").toString();
        QVERIFY(!id.isEmpty());
        monitor.set_observing(true);
        observations->click();
        QCOMPARE(table->topLevelItemCount(), 0);
        QVERIFY(!monitor.window_preview(id).isEmpty());
        elapsed = 30101;
        monitor.refresh(false);
        QVERIFY(timer->isActive());
        QVERIFY(monitor.window_preview(id).isEmpty());
        monitor.refresh(true);
        QTRY_VERIFY(!first_window(monitor, true).isEmpty());
        // A fresh request must not revive the opaque ID of the expired snapshot.
        QVERIFY(monitor.window_preview(id).isEmpty());
        QCOMPARE(table->topLevelItemCount(), 0);

        observations->click();
        QVERIFY(monitor.set_history_minutes(5));
        auto *timeline = panel->findChild<QSlider *>();
        QVERIFY(timeline);
        QVERIFY(QMetaObject::invokeMethod(timer, "timeout"));
        QTRY_VERIFY(timeline->maximum() > 0);
        timeline->setValue(0);
        QCOMPARE(table->topLevelItem(0)->childCount(), 0);
        observations->click();
        observations->click();
        QCOMPARE(timeline->value(), timeline->maximum());
        QTRY_COMPARE(table->topLevelItem(0)->childCount(), 1);
    }

    void observations_discard_a_slow_result_after_a_catalog_change() {
        fixture test;
        DesktopService service(nullptr, test.directory.path(), test.path, {}, fixture::isolated_environment());
        QTRY_VERIFY(service.is_ready());
        app_record record;
        record.id = 1;
        record.name = "Previous";
        record.path = test.directory.filePath("previous");
        service.model.replace({record});
        const auto started = std::make_shared<QSemaphore>();
        const auto resume = std::make_shared<QSemaphore>();
        const auto release = qScopeGuard([resume] { resume->release(); });
        const auto on_gui = std::make_shared<std::atomic_bool>(false);
        monitor_environment environment;
        environment.sample_system = [](bool, bool) { return snapshot(1); };
        environment.can_control = [](quint32, quint64, const QString &) { return false; };
        environment.terminate_one = environment.can_control;
        environment.observation_path = [=, gui = QThread::currentThread()](const app_record &item) {
            if (QThread::currentThread() == gui)
                on_gui->store(true);
            if (item.id == 1) {
                started->release();
                if (!on_gui->load())
                    resume->tryAcquire(1, 5000);
            }
            return item.path;
        };
        SystemMonitor monitor(service, std::make_unique<FixtureWindows>(), std::move(environment));
        auto *panel = monitor.create_page(&test.main);
        test.main.setCentralWidget(panel);
        test.main.show();
        auto *observations = panel->findChild<QPushButton *>("monitor_observations");
        auto *apps = panel->findChild<QTreeWidget *>("observation_apps");
        QVERIFY(observations && apps);
        observations->click();
        QTRY_VERIFY(started->available());
        QVERIFY(!on_gui->load());
        record.id = 2;
        record.name = "Current";
        record.path = test.directory.filePath("current");
        service.model.replace({record});
        emit service.catalog_changed();
        resume->release();
        QTRY_COMPARE(apps->topLevelItemCount(), 1);
        QCOMPARE(apps->topLevelItem(0)->text(0), record.name);
        QVERIFY(!on_gui->load());
    }

    void verified_window_actions() {
        fixture test;
        DesktopService service(nullptr, test.directory.path(), test.path, {}, fixture::isolated_environment());
        QTRY_VERIFY(service.is_ready());
        constexpr quint32 pid = 42;
        constexpr quint64 birth = 150;
        const auto path = test.directory.filePath("program");
        std::atomic_int terminations{0};
        monitor_environment environment;
        environment.sample_system = [&](bool, bool) {
            auto result = snapshot(1);
            result.processes.clear();
            if (!terminations.load())
                result.processes.append({{pid, birth}, "Fixture", path});
            return result;
        };
        environment.can_control = [=](quint32 id, quint64 started, const QString &image) {
            return id == pid && started == birth && image == path;
        };
        environment.terminate_one = [&, valid = environment.can_control](quint32 id, quint64 started,
                                                                         const QString &image) {
            ++terminations;
            return valid(id, started, image);
        };
        QVERIFY(!environment.can_control(pid, birth + 1, path));
        QVERIFY(!environment.can_control(pid, birth, path + ".wrong"));
        auto backend = std::make_unique<FixtureWindows>();
        auto *windows = backend.get();
        windows->target = {11, pid, birth, path, "Synthetic window", {}, false, false, true};
        SystemMonitor monitor(service, std::move(backend), std::move(environment));
        monitor.refresh(true);
        QTRY_VERIFY(monitor.running(0, 1, true).value("windows_ready").toBool());
        const auto visible = first_window(monitor, false);
        const auto id = visible.value("window_id").toString();
        QVERIFY(!id.isEmpty());
        QVERIFY(visible.value("unresponsive").toBool());
        QVERIFY(!visible.contains("title"));
        QCOMPARE(first_window(monitor, true).value("title").toString(), "Synthetic window");
        auto *panel = monitor.create_page(&test.main);
        test.main.setCentralWidget(panel);
        test.main.show();
        auto *table = panel->findChild<QTreeWidget *>("monitor_table");
        QVERIFY(table);
        QVERIFY(table->topLevelItemCount() > 0);
        QVERIFY(table->topLevelItem(0)->text(0).contains("Not responding"));
        auto *child_item = table->topLevelItem(0)->child(0);
        QVERIFY(child_item);
        table->setCurrentItem(child_item);
        QCOMPARE(table->currentItem()->data(0, Qt::UserRole).toString(), id);
        for (auto *button : panel->findChildren<QPushButton *>())
            if (button->text() == "Memory")
                button->click();
        QVERIFY(table->currentItem());
        QCOMPARE(table->currentItem()->data(0, Qt::UserRole).toString(), id);
        QJsonObject response;
        const auto finished = [&](QJsonObject result) { response = result; };
        const auto allowed = [] { return true; };
        QVERIFY(!monitor.request_action("unknown", "close", &test.main, allowed, finished));
        QVERIFY(!monitor.request_action(id, "close", &test.main, [] { return false; }, finished));
        QVERIFY(monitor.request_action(id, "activate", &test.main, allowed, finished));
        QTRY_COMPARE(response.value("status").toString(), "accepted");
        QCOMPARE(windows->activations.load(), 1);
        response = {};
        int checks = 0;
        QVERIFY(monitor.request_action(id, "close", &test.main, [&] { return ++checks < 3; }, finished));
        QTRY_COMPARE(response.value("status").toString(), "denied");
        QCOMPARE(windows->close_requests.load(), 0);
        response = {};
        windows->recycled = true;
        QVERIFY(monitor.request_action(id, "close", &test.main, allowed, finished));
        QTRY_COMPARE(response.value("status").toString(), "stale");
        QCOMPARE(windows->close_requests.load(), 0);
        windows->recycled = false;
        response = {};
        QVERIFY(monitor.request_action(id, "close", &test.main, allowed, finished));
        QTRY_COMPARE(response.value("status").toString(), "accepted");
        QVERIFY(response.value("window_still_visible").toBool());
        QCOMPARE(windows->close_requests.load(), 1);
        QCOMPARE(terminations.load(), 0);
        response = {};
        QVERIFY(monitor.request_action(id, "terminate", &test.main, allowed, finished));
        auto *prompt = test.main.findChild<QMessageBox *>("monitor_confirm_termination");
        QVERIFY(prompt);
        QVERIFY(prompt->property("foradeckPluginProtected").toBool());
        prompt->button(QMessageBox::Cancel)->click();
        QTRY_COMPARE(response.value("status").toString(), "cancelled");
        QTRY_VERIFY(!test.main.findChild<QMessageBox *>("monitor_confirm_termination"));
        QCOMPARE(terminations.load(), 0);
        response = {};
        checks = 0;
        QVERIFY(monitor.request_action(
            id, "terminate", &test.main,
            [&] {
                if (++checks == 3)
                    windows->recycled = true;
                return true;
            },
            finished));
        prompt = test.main.findChild<QMessageBox *>("monitor_confirm_termination");
        QVERIFY(prompt);
        prompt->button(QMessageBox::Yes)->click();
        QTRY_COMPARE(response.value("status").toString(), "stale");
        QTRY_VERIFY(!test.main.findChild<QMessageBox *>("monitor_confirm_termination"));
        QCOMPARE(terminations.load(), 0);
        windows->recycled = false;
        response = {};
        const auto authorized = std::make_shared<std::atomic_bool>(true);
        checks = 0;
        QVERIFY(monitor.request_action(
            id, "terminate", &test.main,
            [&] {
                if (++checks == 3)
                    authorized->store(false);
                return true;
            },
            finished, authorized));
        prompt = test.main.findChild<QMessageBox *>("monitor_confirm_termination");
        QVERIFY(prompt);
        prompt->button(QMessageBox::Yes)->click();
        QTRY_COMPARE(response.value("status").toString(), "denied");
        QTRY_VERIFY(!test.main.findChild<QMessageBox *>("monitor_confirm_termination"));
        QCOMPARE(terminations.load(), 0);
        response = {};
        QVERIFY(monitor.request_action(id, "terminate", &test.main, allowed, finished));
        prompt = test.main.findChild<QMessageBox *>("monitor_confirm_termination");
        QVERIFY(prompt);
        prompt->button(QMessageBox::Yes)->click();
        QTRY_COMPARE(response.value("status").toString(), "accepted");
        QCOMPARE(terminations.load(), 1);
        QCOMPARE(response.value("process_still_running").toBool(true), false);
    }

#ifdef Q_OS_WIN
    void native_close_preserves_sibling_window() {
        if (!system_integration_enabled())
            QSKIP("Native window integration requires FORADECK_TEST_SYSTEM_INTEGRATION=1.");
        const auto name = QStringLiteral("ForaDeckTest-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
        QProcess child;
        child.start(QCoreApplication::applicationFilePath(), {"--monitor-window-fixture", name});
        QVERIFY(child.waitForStarted());
        const auto cleanup = qScopeGuard([&] {
            if (child.state() != QProcess::NotRunning) {
                child.kill();
                child.waitForFinished();
            }
        });
        if (!child.waitForReadyRead(5000)) {
            if (child.state() == QProcess::NotRunning && child.exitCode() == 2)
                QSKIP("Windows does not permit a private test desktop in this session.");
            QFAIL("Could not start the test window pair.");
        }
        QCOMPARE(child.readLine().trimmed(), QByteArray("ready"));
        auto backend = make_workspace_window_backend("windows");
        const auto pid = child.processId();
        bool attached = false, verified = false, rejected = false, preserved = false;
        std::thread probe([&] {
            const auto original = GetThreadDesktop(GetCurrentThreadId());
            const auto desktop = OpenDesktopW(name.toStdWString().c_str(), 0, FALSE,
                                              DESKTOP_READOBJECTS | DESKTOP_WRITEOBJECTS | DESKTOP_ENUMERATE);
            if (!desktop)
                return;
            const auto release = qScopeGuard([&] {
                SetThreadDesktop(original);
                CloseDesktop(desktop);
            });
            if (!SetThreadDesktop(desktop))
                return;
            attached = true;
            const auto windows = backend->monitor_windows();
            if (windows.size() != 2 || windows.first().pid != pid || windows.last().pid != pid)
                return;
            verified = true;
            auto wrong = windows.first();
            ++wrong.process_birth;
            rejected = !backend->request_close(wrong);
            if (!rejected || !backend->request_close(windows.first()))
                return;
            for (int attempt = 0; attempt < 100; ++attempt) {
                const auto remaining = backend->monitor_windows();
                if (remaining.size() == 1 && same_workspace_window(remaining.front(), windows.last())) {
                    preserved = backend->request_close(windows.last());
                    return;
                }
                QThread::msleep(10);
            }
        });
        probe.join();
        if (!attached)
            QSKIP("The private test desktop cannot be inspected in this session.");
        QVERIFY(verified);
        QVERIFY(rejected);
        QVERIFY(preserved);
        QVERIFY(child.waitForFinished(5000) || child.state() == QProcess::NotRunning);
        QCOMPARE(child.exitCode(), 0);
    }
#elif defined(Q_OS_LINUX)
    void native_x11_window_pair() {
        if (qEnvironmentVariableIntValue("FORADECK_TEST_X11_WINDOWS") != 1)
            QSKIP("Run in a dedicated local X11 display with an EWMH window manager.");
        QCOMPARE(QGuiApplication::platformName(), "xcb");
        auto backend = make_workspace_window_backend("xcb");
        const auto initial = backend->snapshot();
        QVERIFY2(initial.can_capture && initial.can_place && !initial.monitors.isEmpty(),
                 qPrintable(initial.limitation));
        const auto name = QUuid::createUuid().toString(QUuid::Id128);
        QProcess child;
        child.start(QCoreApplication::applicationFilePath(), {"--monitor-window-fixture", name});
        QVERIFY(child.waitForStarted());
        const auto cleanup = qScopeGuard([&] {
            if (child.state() != QProcess::NotRunning) {
                child.terminate();
                child.waitForFinished(3000);
            }
        });
        const auto pid = child.processId();
        const auto windows = [&] {
            auto items = backend->monitor_windows();
            items.removeIf([&](const auto &item) { return item.pid != pid || !item.title.startsWith(name); });
            return items;
        };
        QTRY_COMPARE(windows().size(), 2);
        const auto pair = windows();
        const auto target = pair.front();
        auto stale = target;
        ++stale.process_birth;
        QVERIFY(!backend->request_close(stale));
        const auto area = initial.monitors.front().work_area;
        const QRect frame(area.x() + 80, area.y() + 90, area.width() / 3, area.height() / 3);
        QVERIFY(backend->activate_monitored(target));
        QVERIFY(backend->place(target, frame, false));
        const auto moved = [&] {
            return std::ranges::any_of(windows(), [&](const auto &actual) {
                return same_workspace_window(actual, target) &&
                       (actual.frame.topLeft() - frame.topLeft()).manhattanLength() <= 4 &&
                       actual.frame.size() == frame.size();
            });
        };
        QTRY_VERIFY(moved());
        QVERIFY(backend->request_close(target));
        QTRY_COMPARE(windows().size(), 1);
        QVERIFY(same_workspace_window(windows().first(), pair.back()));
        QVERIFY(backend->request_close(pair.back()));
        QTRY_COMPARE(child.state(), QProcess::NotRunning);
        QCOMPARE(child.exitCode(), 0);
    }

    void wayland_preserves_launch_only_limits() {
        auto backend = make_workspace_window_backend("wayland");
        const auto state = backend->snapshot();
        QVERIFY(!state.can_capture && !state.can_place);
        QVERIFY(!state.limitation.isEmpty());
        QVERIFY(backend->monitor_windows().isEmpty());
        QVERIFY(!backend->activate_monitored({}));
        QVERIFY(!backend->request_close({}));
    }
#endif
};

int main(int argc, char **argv) {
#ifdef _WIN32
    if (argc == 3 && QByteArray(argv[1]) == "--monitor-window-fixture")
        return system_integration_enabled() ? window_fixture(QString::fromLatin1(argv[2])) : 1;
#endif
#ifdef Q_OS_LINUX
    const bool native_windows = qEnvironmentVariableIntValue("FORADECK_TEST_X11_WINDOWS") == 1;
#else
    constexpr bool native_windows = false;
#endif
    if (!native_windows)
        qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication application(argc, argv);
    if (!native_windows && QGuiApplication::platformName() != "offscreen")
        return 1;
#ifdef Q_OS_LINUX
    if (argc == 3 && QByteArray(argv[1]) == "--monitor-window-fixture") {
        if (!native_windows || QGuiApplication::platformName() != "xcb")
            return 1;
        QWidget left, right;
        left.setWindowTitle(QString::fromLatin1(argv[2]) + "-left");
        right.setWindowTitle(QString::fromLatin1(argv[2]) + "-right");
        left.show();
        right.show();
        QTimer::singleShot(20000, &application, &QApplication::quit);
        return application.exec();
    }
#endif
    SystemMonitorTest test;
    return QTest::qExec(&test, argc, argv);
}
#include "system_monitor_test.moc"
