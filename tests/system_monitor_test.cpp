#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>
#include <cstdio>
#include <QApplication>
#include <QJsonArray>
#include <QLineEdit>
#include <QMainWindow>
#include <QMessageBox>
#include <QProcess>
#include <QPushButton>
#include <QScopeGuard>
#include <QSlider>
#include <QTemporaryDir>
#include <QTest>
#include <QTreeWidget>
#include <QUuid>
#include <thread>

#include "appearance.h"
#include "Database.h"
#include "DesktopService.h"
#include "Heartbeat.h"
#include "PluginPresentation.h"
#include "system_monitor.h"
#include "usage_charts.h"
#include "WorkspaceCoordinator.h"

namespace {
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
    QString path = directory.filePath("library.db");
    Database db{path};
    QMainWindow main;
    fixture() {
        QSettings settings(directory.filePath("settings.ini"), QSettings::IniFormat);
        settings.setValue("onboarding/completed", false);
        settings.sync();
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
    void sample_with_empty_catalog() {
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

    void empty_catalog_live_history_and_page() {
        fixture test;
        DesktopService service(nullptr, test.directory.path(), test.path);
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

    void verified_window_actions() {
        fixture test;
        DesktopService service(nullptr, test.directory.path(), test.path);
        QTRY_VERIFY(service.is_ready());
        QProcess child;
        child.start(QCoreApplication::applicationFilePath(), {"--monitor-fixture"});
        QVERIFY(child.waitForStarted());
        QVERIFY(child.waitForReadyRead());
        QCOMPARE(child.readLine().trimmed(), QByteArray("ready"));
        const auto cleanup = qScopeGuard([&] {
            if (child.state() != QProcess::NotRunning) {
                child.closeWriteChannel();
                child.waitForFinished();
            }
        });
        const auto all = Heartbeat::sample_system(false, false);
        const auto process =
            std::ranges::find_if(all.processes, [&](const auto &item) { return item.sample.pid == child.processId(); });
        QVERIFY(process != all.processes.cend());
        const auto pid = process->sample.pid;
        const auto birth = process->sample.start_time;
        const auto path = QFileInfo(process->executable).canonicalFilePath();
        QVERIFY(!Heartbeat::terminate_one(pid, birth + 1, path));
        QVERIFY(!Heartbeat::terminate_one(pid, birth, path + ".wrong"));
        if (!Heartbeat::can_control(pid, birth, path))
            QSKIP("This session does not allow control of the test child.");
        auto backend = std::make_unique<FixtureWindows>();
        auto *windows = backend.get();
        windows->target = {11, pid, birth, path, "Synthetic window", {}, false, false, true};
        SystemMonitor monitor(service, std::move(backend));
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
        QCOMPARE(child.state(), QProcess::Running);
        response = {};
        QVERIFY(monitor.request_action(id, "terminate", &test.main, allowed, finished));
        auto *prompt = test.main.findChild<QMessageBox *>("monitor_confirm_termination");
        QVERIFY(prompt);
        QVERIFY(prompt->property("foradeckPluginProtected").toBool());
        prompt->button(QMessageBox::Cancel)->click();
        QTRY_COMPARE(response.value("status").toString(), "cancelled");
        QTRY_VERIFY(!test.main.findChild<QMessageBox *>("monitor_confirm_termination"));
        QCOMPARE(child.state(), QProcess::Running);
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
        QCOMPARE(child.state(), QProcess::Running);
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
        QCOMPARE(child.state(), QProcess::Running);
        response = {};
        QVERIFY(monitor.request_action(id, "terminate", &test.main, allowed, finished));
        prompt = test.main.findChild<QMessageBox *>("monitor_confirm_termination");
        QVERIFY(prompt);
        prompt->button(QMessageBox::Yes)->click();
        QTRY_COMPARE(response.value("status").toString(), "accepted");
        QTRY_COMPARE(child.state(), QProcess::NotRunning);
        QCOMPARE(response.value("process_still_running").toBool(true), false);
    }

#ifdef Q_OS_WIN
    void native_close_preserves_sibling_window() {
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
        return window_fixture(QString::fromLatin1(argv[2]));
#endif
    if (argc == 2 && QByteArray(argv[1]) == "--monitor-fixture") {
        std::puts("ready");
        std::fflush(stdout);
        std::getchar();
        return 0;
    }
    QApplication application(argc, argv);
#ifdef Q_OS_LINUX
    if (argc == 3 && QByteArray(argv[1]) == "--monitor-window-fixture") {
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
