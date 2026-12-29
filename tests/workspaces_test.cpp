#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include "Application.h"
#include "browser_session_fixture.h"
#include "workspace_window_fixture.h"
#include "WorkspaceCoordinator.h"

namespace {
QJsonObject session_tab(const int number, const QString &url, const qint64 accessed) {
    const auto uuid = QString("12345678-0000-4000-8000-%1").arg(number, 12, 10, QChar('0'));
    const QJsonObject entry{{"docshellUUID", uuid}, {"url", url}};
    return {{"index", 1}, {"lastAccessed", accessed}, {"entries", QJsonArray{entry}}};
}

QJsonObject session_window(const QJsonArray &tabs) {
    return {{"tabs", tabs}};
}

bool save_session(const QString &profile, const qint64 updated, const QJsonArray &windows) {
    const QJsonObject session{{"lastUpdate", updated}, {"startTime", 1}};
    const QJsonDocument data(QJsonObject{{"session", session}, {"windows", windows}});
    const auto bytes = firefox_session_fixture(data.toJson(QJsonDocument::Compact));
    QFile file(profile + "/sessionstore-backups/recovery.jsonlz4");
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}

app_record application() {
    app_record record;
    record.id = 17;
    record.name = "Application";
    record.path = QCoreApplication::applicationFilePath();
    record.target_kind = "executable";
    return record;
}

workspace_window window(const quintptr handle = 1) {
    return {handle, 42, 7, application().path, "Window", {300, 100, 400, 400}};
}

workspace_item app_item() {
    workspace_item item;
    item.application_id = application().id;
    return item;
}

workspace_desktop desktop_with_windows(QVector<workspace_window> windows = {}) {
    return {true, true, {}, {{"primary", {0, 0, 1000, 800}, true}}, std::move(windows)};
}

template <typename Save> void check_browser_sets(const app_record &browser, const QString &mode, Save save) {
    auto existing = window();
    existing.executable = browser.path;
    auto left = existing, right = existing;
    left.handle = 2;
    right.handle = 3;
    auto backend = std::make_unique<FakeBackend>(desktop_with_windows({existing}));
    auto *controlled = backend.get();
    QVector<QStringList> launches;
    WorkspaceCoordinator runs(
        std::move(backend),
        [&](const auto &, const auto &, bool, quint64, const auto &, const auto &set) {
            launches.append(set ? set->urls : QStringList{});
            return launches.size();
        },
        [](const auto &) { return false; });
    auto first = app_item();
    first.reuse_existing = false;
    first.browser_set = workspace_browser_set{false, {"https://example.org/a", "https://example.org/b"}};
    first.placement = workspace_placement{"primary", {0, 0, 0.5, 1}};
    auto second = first;
    second.browser_set->urls = {"https://example.org/c", "https://example.org/d"};
    second.placement->geometry.moveLeft(0.5);
    if (mode == "batch-no-placement") {
        first.placement.reset();
        second.placement.reset();
    }
    QVector<workspace_item> items{first, second};
    if (mode == "batch-cancel") {
        auto pending = app_item();
        pending.reuse_existing = false;
        items.append(pending);
    }
    const auto id = runs.prepare({1, "Browser sets", items}, {browser});
    QTRY_VERIFY(runs.awaiting_confirmation());
    QVERIFY(runs.start(id));
    QTRY_COMPARE(launches.size(), 1);
    if (mode != "batch-no-placement")
        controlled->windows({left, existing});
    runs.launch_finished({1, "workspace_launch", operation_state::completed, {}}, existing.pid + 1);
    QTRY_COMPARE_WITH_TIMEOUT(launches.size(), 2, 1500);
    QCOMPARE(launches.front(), first.browser_set->urls);
    QCOMPARE(launches.back(), second.browser_set->urls);
    controlled->windows({right, existing, left});
    runs.launch_finished({2, "workspace_launch", operation_state::completed, {}}, existing.pid + 2);
    if (mode == "batch-cancel") {
        QTRY_COMPARE(launches.size(), 3);
        runs.cancel();
        QVERIFY(save(launches.front(), launches[1]));
        QTest::qWait(300);
        QCOMPARE(runs.outcome(), workspace_outcome::cancelled);
        for (const auto &step : runs.report()) {
            QVERIFY(!step.checking_tabs);
            QCOMPARE(step.confirmed_tabs, 0);
            QVERIFY(!step.placement_attempted);
        }
        return;
    }
    QTRY_VERIFY(runs.report().back().checking_tabs);
    QVERIFY(runs.active());
    QCOMPARE(runs.outcome(), workspace_outcome::none);
    for (const auto &step : runs.report()) {
        QVERIFY(step.checking_tabs);
        QVERIFY(!step.placement_attempted);
    }

    // One session flush, in a different order than either native snapshot.
    if (mode == "batch-replaced")
        left.handle = 4;
    controlled->windows({existing, right, left});
    QVERIFY(save(launches.front(), launches.back()));
    if (mode == "batch-old" || mode == "batch-ambiguous") {
        QTest::qWait(750);
        for (const auto &step : runs.report()) {
            QCOMPARE(step.confirmed_tabs, 0);
            QVERIFY(!step.placement_attempted);
        }
        return;
    }
    for (const auto &step : runs.report()) {
        QTRY_VERIFY_WITH_TIMEOUT(!step.checking_tabs, 3000);
        QCOMPARE(step.confirmed_tabs, 2);
        QCOMPARE(step.placement_verified, mode == "batch");
    }
    const auto windows = controlled->snapshot().windows;
    QCOMPARE(windows[0].frame, existing.frame);
    QCOMPARE(windows[1].frame, mode == "batch" ? QRect(500, 0, 500, 800) : existing.frame);
    QCOMPARE(windows[2].frame, mode == "batch" ? QRect(0, 0, 500, 800) : existing.frame);
    QCOMPARE(runs.outcome(), mode == "batch-replaced" ? workspace_outcome::partial : workspace_outcome::completed);
}

}

class WorkspacesTest : public QObject {
    Q_OBJECT

private slots:
    void capture_review_preserves_dependencies() {
        workspace_capture_review state;
        workspace_item source;
        source.application_id = 1;
        workspace_item browser;
        browser.application_id = 2;
        browser.browser_set = workspace_browser_set{false, {"https://example.invalid/dependent"}};
        QVERIFY(state.merge({source, browser}, {0, 1}));
        state.draft.items[0].condition = workspace_condition{};
        state.draft.items[1].requires_ready = true;
        state.draft.items[1].enabled = false;
        browser.application_id = 3;
        QVERIFY(state.merge({source, browser, browser}, {0, 1, 2}));
        QCOMPARE(state.draft.items[1].application_id, 3);
        QVERIFY(state.draft.items[1].requires_ready && !state.draft.items[1].enabled);
        QVERIFY(state.draft.items[2].requires_ready);
        const auto previous = state.draft;
        QVERIFY(!state.merge({browser}, {1}));
        QCOMPARE(state.draft, previous);
        source.application_id = 4;
        QVERIFY(!state.merge({source, browser}, {0, 1}));
        QCOMPARE(state.draft, previous);
    }

    void capture_confidence() {
        const auto test_app = application();
        auto other = test_app;
        other.id++;
        other.name = test_app.name;
        other.arguments = "--another-profile";
        auto unknown = window(2);
        unknown.executable = "/unrecognized";
        const auto desktop = desktop_with_windows({window(), unknown});
        const auto candidates = workspace_capture(desktop, {test_app});
        QCOMPARE(candidates.size(), 2);
        QCOMPARE(candidates.front().item->application_id, test_app.id);
        QVERIFY(candidates.front().item->placement.has_value());
        QVERIFY(!candidates.back().item);
        QVERIFY(!workspace_capture(desktop, {test_app, other}).front().item);
        QVERIFY(workspace_capture({}, {test_app}).isEmpty());
    }

#ifdef Q_OS_LINUX
    void capture_does_not_assign_a_shared_interpreter() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QFile runtime(directory.filePath("python3"));
        QVERIFY(runtime.open(QIODevice::WriteOnly));
        runtime.close();
        QVERIFY(runtime.setPermissions(QFile::ReadOwner | QFile::ExeOwner));
        QFile entry(directory.filePath("first.desktop"));
        QVERIFY(entry.open(QIODevice::WriteOnly));
        QVERIFY(entry.write(QString("[Desktop Entry]\nType=Application\nName=First\nExec=\"%1\" first.py\n")
                                .arg(runtime.fileName())
                                .toUtf8()) > 0);
        entry.close();
        auto app = Application::resolve_application(entry.fileName());
        app.id = 1;
        auto other = window();
        other.executable = QFileInfo(runtime).canonicalFilePath();
        other.title = "second.py";
        const auto candidates = workspace_capture(desktop_with_windows({other}), {app});
        QCOMPARE(candidates.size(), 1);
        QVERIFY(!candidates.front().item);
        QVERIFY(candidates.front().launch_options.isEmpty());
        QCOMPARE(candidates.front().window.executable, other.executable);
        QVERIFY(candidates.front().window_placement);
    }
#endif

    void client_layout_requires_an_unchanged_choice() {
        auto backend = std::make_unique<FakeBackend>(desktop_with_windows({window()}));
        auto *controlled = backend.get();
        int opened = 0;
        WorkspaceCoordinator runs(
            std::move(backend), [](const auto &...) { return 0; },
            [&](const auto &) {
                ++opened;
                return true;
            });
        auto item = app_item();
        item.placement = workspace_placement{"primary", {0, 0, 0.5, 1}};
        item.condition = workspace_condition{};
        workspace_item dependent;
        dependent.kind = workspace_item_kind::url;
        dependent.target = "https://example.invalid/";
        dependent.requires_ready = true;
        for (const bool choose : {false, true}) {
            controlled->windows({window()});
            const auto id = runs.prepare({1, "Guard", {item, dependent}}, {application()});
            QTRY_VERIFY(runs.awaiting_confirmation());
            QCOMPARE(runs.window_choices().size(), 1);
            if (choose)
                QVERIFY(runs.choose_window(id, 0, 2));
            auto other = window();
            if (choose)
                other.title = "Another project";
            controlled->windows({other});
            QVERIFY(runs.start(id));
            QTRY_VERIFY(!runs.active());
            QCOMPARE(runs.report()[0].state, workspace_step_state::skipped);
            QCOMPARE(controlled->snapshot().windows.front().frame, other.frame);
            QCOMPARE(opened, 0);
        }
    }

    void browser_snapshots_are_ranked_without_assigning_windows() {
        workspace_window first = window();
        first.executable = "chrome.exe";
        first.title = "Research - Google Chrome";
        auto second = first;
        ++second.handle;
        browser_capture_window saved{"chrome", {}, "Research", {{"Research", "https://example.org/research", {}}}};
        saved.source = browser_capture_source::saved_session;
        saved.profile_id = "profile:Research";
        saved.last_active_ms = 100;
        auto closed = saved;
        closed.active_title = "Closed window";
        closed.profile_id = "profile:Other";
        closed.last_active_ms = 200;
        auto live = saved;
        live.source = browser_capture_source::devtools;
        live.profile_id.clear();
        auto firefox = live;
        firefox.family = "firefox";
        const QVector<browser_capture_window> snapshots{closed, saved, live, firefox};
        const QVector<qsizetype> expected{2, 1, 0};
        QCOMPARE(workspace_browser_snapshots(first, snapshots), expected);
        QCOMPARE(workspace_browser_snapshots(second, snapshots), expected);
    }

    void normalized_work_area() {
        const QVector<workspace_monitor> monitors{{"primary", {-1920, 60, 1920, 1020}, true},
                                                  {"small", {0, 40, 360, 180}, false}};
        auto candidate = window();
        candidate.frame = {-2000, 20, 480, 1000};
        const auto placement = workspace_capture_placement(candidate, monitors);
        QVERIFY(placement.has_value());
        QCOMPARE(placement->monitor_id, QString("primary"));
        QCOMPARE(placement->geometry.x(), 0.0);
        QCOMPARE(placement->geometry.y(), 0.0);
        const auto *fallback = workspace_find_monitor("disconnected", monitors);
        QCOMPARE(fallback->id, QString("primary"));
        workspace_placement corner{"small", {0.99, 0.99, 0.01, 0.01}};
        const auto clamped = workspace_restore_frame(corner, monitors.back().work_area);
        QVERIFY(monitors.back().work_area.contains(clamped));
        QCOMPARE(clamped.size(), QSize(160, 96));
    }

    void reuses_and_verifies_placement() {
        auto backend = std::make_unique<FakeBackend>(desktop_with_windows({window()}));
        auto *controlled = backend.get();
        int launch_count = 0;
        WorkspaceCoordinator runs(
            std::move(backend),
            [&](const auto &, const auto &, bool, quint64, const auto &, const auto &) { return ++launch_count; },
            [](const auto &) { return false; });
        auto item = app_item();
        item.placement = workspace_placement{"removed", {0.5, 0, 0.5, 1}, false};
        const auto id = runs.prepare({1, "Work", {item}}, {application()});
        QTRY_VERIFY(runs.awaiting_confirmation());
        QVERIFY(runs.start(id));
        QTRY_COMPARE(runs.outcome(), workspace_outcome::completed);
        QCOMPARE(launch_count, 0);
        QVERIFY(runs.report().front().reused);
        QVERIFY(runs.report().front().placement_verified);
        QCOMPARE(controlled->snapshot().windows.front().frame, QRect(500, 0, 500, 800));
    }

    void ambiguous_reuse_is_skipped() {
        auto backend = std::make_unique<FakeBackend>(desktop_with_windows({window(), window(2)}));
        int launches = 0;
        WorkspaceCoordinator runs(
            std::move(backend),
            [&](const auto &, const auto &, bool, quint64, const auto &, const auto &) { return ++launches; },
            [](const auto &) { return false; });
        const auto id = runs.prepare({1, "Work", {app_item()}}, {application()});
        QTRY_VERIFY(runs.awaiting_confirmation());
        QVERIFY(!runs.choose_window(id, 0, 2));
        QVERIFY(!runs.choose_window(id, 0, 3));
        runs.start(id);
        QTRY_COMPARE(runs.outcome(), workspace_outcome::failed);
        QCOMPARE(runs.report().front().state, workspace_step_state::skipped);
        QCOMPARE(launches, 0);
    }

    void automatic_selection_skips_many_identical_windows() {
        QVector<workspace_window> windows;
        for (quintptr handle = 1; handle <= 1024; ++handle)
            windows.append(window(handle));
        auto backend = std::make_unique<FakeBackend>(desktop_with_windows(std::move(windows)));
        auto *controlled = backend.get();
        WorkspaceCoordinator runs(
            std::move(backend), [](const auto &...) { return 0; }, [](const auto &) { return false; });
        const auto id = runs.prepare({1, "Work", {app_item()}}, {application()});
        QTRY_VERIFY(runs.awaiting_confirmation());
        QVERIFY(runs.choose_windows_automatically(id));
        QCOMPARE(runs.report().front().state, workspace_step_state::skipped);
        QVERIFY(runs.start(id));
        QTRY_COMPARE(runs.outcome(), workspace_outcome::failed);
        QCOMPARE(controlled->activation_count.load(), 0);
        QCOMPARE(controlled->placement_count.load(), 0);
    }

    void corrects_only_the_initial_dpi_resize_data() {
        QTest::addColumn<bool>("manual");
        QTest::addColumn<bool>("delayed");
        QTest::newRow("150-to-100") << false << false;
        QTest::newRow("transient-success") << false << true;
        QTest::newRow("user-moved") << true << true;
    }

    void corrects_only_the_initial_dpi_resize() {
        QFETCH(bool, manual);
        QFETCH(bool, delayed);
        auto source = window();
        source.dpi = 144;
        auto desktop = desktop_with_windows({source});
        desktop.monitors.append({"side", {-1500, 0, 1500, 900}, false});
        auto backend = std::make_unique<FakeBackend>(desktop);
        auto *controlled = backend.get();
        controlled->destination_dpi = 96;
        controlled->defer_dpi = delayed;
        if (manual)
            controlled->manual_offset = QPoint(5, 20);
        WorkspaceCoordinator runs(
            std::move(backend), [](const auto &...) { return 0; }, [](const auto &) { return false; });
        auto item = app_item();
        item.placement = workspace_placement{"side", {0, 0, 0.8, 0.8}};
        const auto id = runs.prepare({1, "Mixed scale", {item}}, {application()});
        QTRY_VERIFY(runs.awaiting_confirmation());
        QVERIFY(runs.start(id));
        QTRY_VERIFY(!runs.active());
        QCOMPARE(runs.report()[0].placement_verified, !manual);
        QCOMPARE(controlled->placement_count.load(), manual ? 1 : 2);
        QCOMPARE(controlled->snapshot().windows.first().frame,
                 manual ? QRect(-1495, 20, 800, 480) : QRect(-1500, 0, 1200, 720));
    }

    void conflicting_catalog_configurations_prevent_reuse() {
        auto backend = std::make_unique<FakeBackend>(desktop_with_windows({window()}));
        int launches = 0;
        WorkspaceCoordinator runs(
            std::move(backend),
            [&](const auto &, const auto &, bool, quint64, const auto &, const auto &) { return ++launches; },
            [](const auto &) { return false; });
        auto configured = application();
        configured.id++;
        configured.arguments = "--custom";
        const auto id = runs.prepare({1, "Work", {app_item()}}, {application(), configured});
        QTRY_VERIFY(runs.awaiting_confirmation());
        QCOMPARE(runs.window_choices().size(), 1);
        QVERIFY(runs.window_choices().front().windows.isEmpty());
        QVERIFY(!runs.choose_window(id, 0, 2));
        QVERIFY(runs.start(id));
        QTRY_COMPARE(runs.outcome(), workspace_outcome::failed);
        QCOMPARE(runs.report().front().state, workspace_step_state::skipped);
        QCOMPARE(launches, 0);
    }

    void choose_window_rechecks_identity_and_layout() {
        auto first = window(), second = window(2);
        first.title = "Project A";
        second.title = "Project B";
        auto backend = std::make_unique<FakeBackend>(desktop_with_windows({first, second}));
        auto *controlled = backend.get();
        int launches = 0;
        WorkspaceCoordinator runs(
            std::move(backend),
            [&](const auto &, const auto &, bool, quint64, const auto &, const auto &) { return ++launches; },
            [](const auto &) { return false; });
        auto item = app_item();
        item.id = 121;
        item.placement = workspace_placement{"primary", {0.5, 0, 0.5, 1}};
        const workspace_record workspace{2, "Projects", {item}};
        const auto id = runs.prepare(workspace, {application()});
        QTRY_VERIFY(runs.awaiting_confirmation());
        QCOMPARE(runs.window_choices().front().windows.size(), 2);
        QVERIFY(runs.choose_window(id, 0, 3));
        controlled->windows({second, first});
        QVERIFY(runs.start(id));
        QTRY_COMPARE(runs.outcome(), workspace_outcome::completed);
        QCOMPARE(controlled->snapshot().windows.back().frame, first.frame);
        QCOMPARE(controlled->snapshot().windows.front().frame, QRect(500, 0, 500, 800));
        QVERIFY(!runs.can_retry(workspace, item.id));
        const auto next = runs.prepare(workspace, {application()});
        QTRY_VERIFY(runs.awaiting_confirmation());
        QVERIFY(!runs.choose_window(id, 0, 3));
        QVERIFY(runs.choose_window(next, 0, 3));
        first.frame.translate(1, 0);
        controlled->windows({first});
        QVERIFY(runs.start(next));
        QTRY_COMPARE(runs.outcome(), workspace_outcome::failed);
        QCOMPARE(controlled->snapshot().windows.front().frame, first.frame);
        QVERIFY(runs.can_retry(workspace, item.id));
        auto changed = workspace;
        changed.items.front().launch_profile = "configured";
        QVERIFY(!runs.can_retry(changed, item.id));
        changed = workspace;
        changed.items.front().requires_ready = true;
        QVERIFY(!runs.can_retry(changed, item.id));

        const auto automatic = runs.prepare(workspace, {application()});
        QTRY_VERIFY(runs.awaiting_confirmation());
        QCOMPARE(runs.window_choices().front().windows.size(), 1);
        QVERIFY(runs.choose_window(automatic, 0, 2));
        controlled->windows({first, second});
        const int moves = controlled->placement_count.load();
        QVERIFY(runs.start(automatic));
        QTRY_COMPARE(runs.outcome(), workspace_outcome::failed);
        QCOMPARE(runs.report().front().state, workspace_step_state::skipped);
        QCOMPARE(controlled->placement_count.load(), moves);
        QCOMPARE(launches, 0);
    }

    void retry_is_confined_to_an_unchanged_unaccepted_resource() {
        int first = 0, second = 0;
        WorkspaceCoordinator runs(
            std::make_unique<FakeBackend>(desktop_with_windows()),
            [](const auto &, const auto &, bool, quint64, const auto &, const auto &) { return 0; },
            [&](const QUrl &url) {
                if (url.path() == "/one") {
                    ++first;
                    return true;
                }
                return ++second > 1;
            });
        workspace_item one;
        one.id = 1;
        one.kind = workspace_item_kind::url;
        one.target = "https://example.org/one";
        auto two = one;
        two.id = 2;
        two.target = "https://example.org/two";
        const workspace_record workspace{92, "Study", {one, two}};
        const auto id = runs.prepare(workspace, {});
        QTRY_VERIFY(runs.awaiting_confirmation());
        catalog_snapshot snapshot;
        snapshot.workspaces.append(workspace);
        QVERIFY(runs.matches_catalog(snapshot));
        snapshot.workspaces.front().items.front().enabled = false;
        QVERIFY(!runs.matches_catalog(snapshot));
        QVERIFY(runs.start(id));
        QTRY_COMPARE(runs.outcome(), workspace_outcome::partial);
        QCOMPARE(first, 1);
        QCOMPARE(second, 1);
        QVERIFY(!runs.can_retry(workspace, one.id));
        QVERIFY(runs.can_retry(workspace, two.id));
        QVERIFY(!runs.prepare(workspace, {}, one.id));
        QVERIFY(!runs.prepare(snapshot.workspaces.front(), {}, two.id));
        const auto retry = runs.prepare(workspace, {}, two.id);
        QTRY_VERIFY(runs.awaiting_confirmation());
        QVERIFY(runs.start(retry));
        QTRY_COMPARE(runs.outcome(), workspace_outcome::completed);
        QCOMPARE(first, 1);
        QCOMPARE(second, 2);
        QCOMPARE(runs.report().size(), 1);
        QCOMPARE(runs.report().front().item_id, two.id);
        QVERIFY(!runs.can_retry(workspace, two.id));
    }

    void x11_placement_restores_only_the_unchanged_window_data() {
        QTest::addColumn<QString>("mode");
        QTest::addColumn<QString>("events");
        QTest::newRow("refused initially") << QString("denied") << QString();
        QTest::newRow("invalid initial size") << QString("size") << QString();
        QTest::newRow("resize refused") << QString("resize") << QString("UM");
        QTest::newRow("normal borders too large") << QString("borders") << QString("UM");
        QTest::newRow("move refused") << QString("refused") << QString("UPM");
        QTest::newRow("user moved") << QString("moved") << QString("UP");
        QTest::newRow("new window") << QString("replaced") << QString("UP");
        QTest::newRow("accepted") << QString("accepted") << QString("UP");
    }

    void x11_placement_restores_only_the_unchanged_window() {
        QFETCH(QString, mode);
        QFETCH(QString, events);
        workspace_detail::x11_window original{window(), {}, true, true};
        original.window.maximized = true;
        if (mode == "size")
            original.decorations = {500, 0, 0, 0};
        workspace_detail::x11_window normal{window(), {}};
        if (mode == "borders")
            normal.decorations = {500, 0, 0, 0};
        QString observed;
        const auto allowed = [&](bool restoring) { return mode != "denied" && (restoring || mode != "resize"); };
        const auto state = [&](bool add, bool horizontal, bool vertical) {
            observed += add ? 'M' : 'U';
            return horizontal && vertical;
        };
        const auto inspect = [&](bool) { return std::optional{normal}; };
        const auto place = [&](const auto &, const auto &) {
            observed += 'P';
            if (mode == "moved")
                normal.window.frame.translate(30, 30);
            if (mode == "replaced")
                ++normal.window.process_birth;
            return mode == "accepted";
        };
        QCOMPARE(workspace_detail::place_x11_window(original, {0, 0, 500, 500}, false, allowed, state, inspect, place),
                 mode == "accepted");
        QCOMPARE(observed, events);
    }

    void changed_window_during_positioning_data() {
        QTest::addColumn<QString>("change");
        QTest::newRow("user moved") << QString("move");
        QTest::newRow("title changed") << QString("title");
        QTest::newRow("second match") << QString("second");
        QTest::newRow("second match after activation") << QString("activation");
    }

    void changed_window_during_positioning() {
        QFETCH(QString, change);
        auto original = window();
        auto backend = std::make_unique<FakeBackend>(desktop_with_windows({original}));
        auto *controlled = backend.get();
        WorkspaceCoordinator runs(
            std::move(backend), [](const auto &, const auto &, bool, quint64, const auto &, const auto &) { return 0; },
            [](const auto &) { return false; });
        auto item = app_item();
        item.placement = workspace_placement{"primary", {0.0, 0.0, 0.5, 1.0}};
        const auto id = runs.prepare({1, "Layouts", {item}}, {application()});
        QTRY_VERIFY(runs.awaiting_confirmation());
        QVERIFY(runs.choose_windows_automatically(id));
        if (change == "move")
            original.frame.translate(-10, 10);
        if (change == "title")
            original.title += " changed";
        const bool activated = change == "activation";
        if (activated)
            controlled->appearing_on_activation = window(2);
        connect(&runs, &WorkspaceCoordinator::changed, &runs, [&] {
            if (runs.report().front().state == workspace_step_state::positioning)
                controlled->windows(change == "second" ? QVector<workspace_window>{original, window(2)}
                                                       : QVector<workspace_window>{original});
        });
        QVERIFY(runs.start(id));
        QTRY_COMPARE(runs.outcome(), activated ? workspace_outcome::partial : workspace_outcome::failed);
        QCOMPARE(runs.report().front().state, activated ? workspace_step_state::reused : workspace_step_state::skipped);
        QVERIFY(!runs.report().front().placement_attempted);
        QCOMPARE(controlled->activation_count.load(), activated ? 1 : 0);
        QCOMPARE(controlled->placement_count.load(), 0);
        QCOMPARE(controlled->snapshot().windows.front().frame, original.frame);
    }

    void cancellation_before_dispatch_never_sends_a_request() {
        int launches = 0;
        WorkspaceCoordinator runs(
            std::make_unique<FakeBackend>(desktop_with_windows()),
            [&](const auto &, const auto &, bool, quint64, const auto &, const auto &) { return ++launches; },
            [](const auto &) { return false; });
        auto item = app_item();
        item.id = 3;
        const workspace_record record{1, "Work", {item}};
        const auto id = runs.prepare(record, {application()});
        QTRY_VERIFY(runs.awaiting_confirmation());
        connect(&runs, &WorkspaceCoordinator::changed, &runs, [&] {
            if (runs.report().front().state == workspace_step_state::launching)
                runs.cancel();
        });
        QVERIFY(runs.start(id));
        QTRY_COMPARE(runs.outcome(), workspace_outcome::cancelled);
        QCOMPARE(launches, 0);
        QVERIFY(runs.can_retry(record, item.id));
    }

    void cancel_ignores_late_acceptance() {
        quint64 launch_count = 0;
        WorkspaceCoordinator::launch_token old_token;
        auto backend = std::make_unique<FakeBackend>(desktop_with_windows());
        WorkspaceCoordinator runs(
            std::move(backend),
            [&](const auto &, const auto &, bool, quint64, const auto &token, const auto &) {
                old_token = token;
                return ++launch_count;
            },
            [](const auto &) { return false; }, 2000);
        const workspace_record record{1, "Work", {app_item()}};
        const auto first = runs.prepare(record, {application()});
        QCOMPARE(runs.prepare(record, {application()}), 0U);
        QTRY_VERIFY(runs.awaiting_confirmation());
        QVERIFY(runs.start(first));
        QTRY_COMPARE(launch_count, 1U);
        runs.cancel();
        QCOMPARE(old_token->load(), 0U);
        QCOMPARE(runs.outcome(), workspace_outcome::cancelled);
        const auto second = runs.prepare(record, {application()});
        QVERIFY(second > first);
        QTRY_VERIFY(runs.awaiting_confirmation());
        QVERIFY(runs.start(second));
        QTRY_COMPARE(launch_count, 2U);
        runs.launch_finished({1, "workspace_launch", operation_state::completed, {}});
        QCOMPARE(runs.report().front().state, workspace_step_state::launching);
        runs.launch_finished({2, "workspace_launch", operation_state::completed, {}}, window().pid);
        QCOMPARE(runs.report().front().state, workspace_step_state::waiting);
        runs.cancel();
    }

    void waits_for_a_window_then_times_out() {
        auto backend = std::make_unique<FakeBackend>(desktop_with_windows());
        WorkspaceCoordinator runs(
            std::move(backend), [](const auto &, const auto &, bool, quint64, const auto &, const auto &) { return 1; },
            [](const auto &) { return false; }, 50);
        const auto id = runs.prepare({1, "Work", {app_item()}}, {application()});
        QTRY_VERIFY(runs.awaiting_confirmation());
        runs.start(id);
        QTRY_COMPARE(runs.report().front().state, workspace_step_state::launching);
        runs.launch_finished({1, "workspace_launch", operation_state::completed, {}}, window().pid);
        QTRY_COMPARE(runs.outcome(), workspace_outcome::partial);
        QCOMPARE(runs.report().front().state, workspace_step_state::unverified);
        QVERIFY(runs.report().front().opened);
    }

    void firefox_application_launch_data() {
        QTest::addColumn<QString>("mode");
        QTest::newRow("tab-in-running-browser") << QString("tab");
        QTest::newRow("tab-with-saved-layout") << QString("layout");
        QTest::newRow("handed-off-window-needs-review") << QString("review");
        QTest::newRow("new-process-with-layout") << QString("new");
        QTest::newRow("readiness-still-required") << QString("condition");
    }

    void firefox_application_launch() {
        QFETCH(QString, mode);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        auto browser = application();
#ifdef Q_OS_WIN
        browser.path = directory.filePath("firefox.exe");
#else
        browser.path = directory.filePath("firefox");
#endif
        QVERIFY(QFile::copy(application().path, browser.path));
        browser.arguments = "https://example.invalid/page";
        auto existing = window();
        existing.executable = browser.path;
        auto backend = std::make_unique<FakeBackend>(desktop_with_windows({existing}));
        auto *controlled = backend.get();
        int launches = 0;
        int links = 0;
        WorkspaceCoordinator runs(
            std::move(backend), [&](const auto &...) { return ++launches; },
            [&](const auto &) {
                ++links;
                return true;
            });
        auto item = app_item();
        if (mode == "layout" || mode == "review" || mode == "new")
            item.placement = workspace_placement{"primary", {0.5, 0, 0.5, 1}};
        workspace_item next;
        next.kind = workspace_item_kind::url;
        next.target = "https://example.invalid/next";
        if (mode == "condition") {
            item.condition = workspace_condition{};
            next.requires_ready = true;
        }
        const auto id = runs.prepare({1, "Browser", {item, next}}, {browser});
        QTRY_VERIFY(runs.awaiting_confirmation());
        QVERIFY(runs.start(id));
        QTRY_COMPARE(launches, 1);
        auto added = existing;
        added.title = "Page";
        added.handle = 2;
        const auto launched_pid = existing.pid + 1;
        if (mode == "new" || mode == "condition")
            added.pid = launched_pid;
        if (mode == "review" || added.pid == launched_pid)
            controlled->windows({existing, added});
        runs.launch_finished({1, "workspace_launch", operation_state::completed, {}}, launched_pid);
        if (mode == "condition") {
            QTRY_VERIFY(runs.awaiting_readiness());
            QCOMPARE(links, 0);
            runs.confirm_readiness(id, false);
            QTRY_VERIFY(!runs.active());
            QCOMPARE(links, 0);
            QCOMPARE(runs.report().back().state, workspace_step_state::skipped);
            return;
        }
        if (mode == "tab")
            QCOMPARE(runs.report().front().state, workspace_step_state::opened);
        QTRY_VERIFY_WITH_TIMEOUT(!runs.active(), 2500);
        QCOMPARE(links, 1);
        const auto &step = runs.report().front();
        QVERIFY(step.opened && !step.reused && !step.checking_tabs && !step.tabs_observed);
        QCOMPARE(step.state, mode == "new" ? workspace_step_state::positioned : workspace_step_state::opened);
        QCOMPARE(step.window_ms >= 0, mode == "new" || mode == "review");
        QCOMPARE(runs.can_review_placement(0), mode == "review");
        QCOMPARE(step.placement_verified, mode == "new");
        QCOMPARE(controlled->placement_count.load(), mode == "new" ? 1 : 0);
        QCOMPARE(controlled->snapshot().windows.front().frame, existing.frame);
        QCOMPARE(runs.outcome(),
                 mode == "layout" || mode == "review" ? workspace_outcome::partial : workspace_outcome::completed);
        if (mode == "review") {
            runs.review_placement(0, [&](const auto &candidate, const auto &, const auto &, bool) {
                return same_workspace_window(candidate, added);
            });
            QTRY_COMPARE(runs.outcome(), workspace_outcome::completed);
            QCOMPARE(controlled->snapshot().windows.front().frame, existing.frame);
            QCOMPARE(controlled->snapshot().windows.back().frame, QRect(500, 0, 500, 800));
            QCOMPARE(launches, 1);
        }
    }

    void only_places_windows_from_the_launched_process() {
        auto backend = std::make_unique<FakeBackend>(desktop_with_windows({window(1)}));
        auto *controlled = backend.get();
        int requests = 0;
        WorkspaceCoordinator runs(
            std::move(backend),
            [&](const auto &, const auto &, bool fresh, quint64, const auto &, const auto &) {
                requests += fresh;
                return 7;
            },
            [](const auto &) { return false; }, 2000);
        auto item = app_item();
        item.reuse_existing = false;
        item.placement = workspace_placement{"primary", {0.5, 0, 0.5, 1}};
        const auto id = runs.prepare({1, "Work", {item}}, {application()});
        QTRY_VERIFY(runs.awaiting_confirmation());
        QVERIFY(runs.start(id));
        QTRY_COMPARE(requests, 1);
        auto unrelated = window(2);
        unrelated.pid++;
        controlled->windows({window(1), unrelated});
        auto launched = window(3);
        launched.pid += 2;
        runs.launch_finished({7, "workspace_launch", operation_state::completed, {}}, launched.pid);
        QTest::qWait(100);
        QCOMPARE(runs.report().front().state, workspace_step_state::waiting);
        controlled->windows({window(1), unrelated, launched});
        QTRY_COMPARE(runs.outcome(), workspace_outcome::completed);
        const auto current = controlled->snapshot().windows;
        QCOMPARE(current[0].frame, window(1).frame);
        QCOMPARE(current[1].frame, unrelated.frame);
        QCOMPARE(current[2].frame, QRect(500, 0, 500, 800));
    }

    void uses_explicit_browser_profile_and_launches_on_wayland() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        auto browser = application();
#ifdef Q_OS_WIN
        browser.path = temp.filePath("chrome.exe");
#else
        browser.path = temp.filePath("chrome");
#endif
        QVERIFY(QFile::copy(application().path, browser.path));
        browser.default_launch_profile = "private";
        auto item = app_item();
        item.launch_profile = "normal";
        item.placement = workspace_placement{"primary", {0, 0, 0.5, 1}};
        QString profile;
        WorkspaceCoordinator runs(
            std::make_unique<FakeBackend>(workspace_desktop{}),
            [&](const auto &, const QString &selected, bool, quint64, const auto &, const auto &) {
                profile = selected;
                return 9;
            },
            [](const auto &) { return false; });
        const auto id = runs.prepare({1, "Browser", {item}}, {browser});
        QTRY_VERIFY(runs.awaiting_confirmation());
        QVERIFY(runs.start(id));
        QTRY_COMPARE(profile, QString("normal"));
        runs.launch_finished({9, "workspace_launch", operation_state::completed, {}});
        QCOMPARE(runs.outcome(), workspace_outcome::partial);
        QVERIFY(runs.report().front().opened);
        QVERIFY(!runs.report().front().placement_attempted);
    }

    void firefox_checks_all_tabs_in_a_new_window_data() {
        QTest::addColumn<bool>("placement");
        QTest::addColumn<QString>("mode");
        QTest::newRow("two-sets-one-flush") << true << QString("batch");
        QTest::newRow("two-sets-no-placement") << false << QString("batch-no-placement");
        QTest::newRow("two-sets-cancelled") << true << QString("batch-cancel");
        QTest::newRow("two-sets-replaced-window") << true << QString("batch-replaced");
        QTest::newRow("two-sets-old-tabs") << true << QString("batch-old");
        QTest::newRow("two-sets-ambiguous-tabs") << true << QString("batch-ambiguous");
        QTest::newRow("forwarded-request") << true << QString("forwarded");
        QTest::newRow("no-new-window") << true << QString("same-window");
        QTest::newRow("third-window-order-independent") << true << QString("third");
        QTest::newRow("old-urls-only") << true << QString("old");
        QTest::newRow("different-owner") << true << QString("foreign");
        QTest::newRow("window-changed-before-confirmation") << true << QString("changed");
        QTest::newRow("moved-before-confirmation") << true << QString("moved");
        QTest::newRow("next-resource-failed") << true << QString("mixed");
        QTest::newRow("placement-no-readback") << true << QString("ignored");
        QTest::newRow("no-placement") << false << QString("forwarded");
        QTest::newRow("slow-cold-window") << true << QString("cold");
        QTest::newRow("private") << false << QString("private");
        QTest::newRow("unknown-profile") << false << QString("unknown");
        QTest::newRow("two-new-windows") << true << QString("ambiguous");
        QTest::newRow("next-run") << true << QString("superseded");
        QTest::newRow("cancel-during-late-snapshot") << true << QString("cancel-late");
        QTest::newRow("timeout-then-check-without-relaunch") << true << QString("recheck");
        QTest::newRow("partial-then-complete") << true << QString("partial");
    }

    void firefox_checks_all_tabs_in_a_new_window() {
        QFETCH(bool, placement);
        QFETCH(QString, mode);
        const bool cold = mode == "cold";
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        auto browser = application();
#ifdef Q_OS_WIN
        const char *variable = "APPDATA";
        const auto root = directory.filePath("Mozilla/Firefox");
        browser.path = directory.filePath("firefox.exe");
#else
        const char *variable = "HOME";
        const auto root = directory.filePath(".mozilla/firefox");
        browser.path = directory.filePath("firefox");
#endif
        const auto original = qgetenv(variable);
        const auto restore = qScopeGuard([&] {
            if (original.isNull())
                qunsetenv(variable);
            else
                qputenv(variable, original);
        });
        QVERIFY(qputenv(variable, QFile::encodeName(directory.path())));
        QVERIFY(QFile::copy(application().path, browser.path));
        const auto profile = root + "/main";
        QVERIFY(QDir().mkpath(profile + "/sessionstore-backups"));
        QFile config(root + "/profiles.ini");
        QVERIFY(config.open(QIODevice::WriteOnly));
        QVERIFY(config.write("[Profile0]\nName=main\nPath=main\n") > 0);
        if (mode == "unknown") {
            QVERIFY(QDir().mkpath(root + "/other"));
            QVERIFY(config.write("[Profile1]\nName=other\nPath=other\n") > 0);
        }
        config.close();
        if (mode == "unknown") {
            QVERIFY(foradeck::firefox_workspace_profile(browser, {}).isEmpty());
            QCOMPARE(foradeck::firefox_workspace_profile(browser, "profile:" + profile),
                     QFileInfo(profile).canonicalFilePath());
        }
        if (mode.startsWith("batch")) {
            const auto prior = session_window({session_tab(1, "https://example.org/old", 10)});
            QVERIFY(save_session(profile, 100, {prior}));
            check_browser_sets(browser, mode, [&](const QStringList &left, const QStringList &right) {
                const auto now = QDateTime::currentMSecsSinceEpoch();
                const auto a = session_window({session_tab(2, left[0], now), session_tab(3, left[1], now)});
                auto b = session_window({session_tab(4, right[0], now), session_tab(5, right[1], now)});
                auto old = prior;
                if (mode == "batch-old") {
                    old = session_window({session_tab(1, right[0], now), session_tab(6, right[1], now)});
                    b = session_window({session_tab(4, right[0], now)});
                } else if (mode == "batch-ambiguous") {
                    b = session_window({session_tab(4, right[0], now), session_tab(5, right[1], now),
                                        session_tab(6, left[0], now), session_tab(7, left[1], now)});
                }
                return save_session(profile, now, {a, b, old});
            });
            return;
        }
        const auto first = QStringLiteral("https://example.org/a?q=1");
        const auto second = QStringLiteral("https://example.org/b#top");
        const auto old_window = session_window({session_tab(1, first, 10)});
        const bool multiple = mode == "third" || mode == "old";
        const auto other_window = session_window({session_tab(4, first, 20), session_tab(5, second, 20)});
        if (!cold)
            QVERIFY(
                save_session(profile, 100, multiple ? QJsonArray{old_window, other_window} : QJsonArray{old_window}));
        auto existing = window();
        existing.executable = browser.path;
        auto extra = existing;
        extra.handle = 3;
        auto backend = std::make_unique<FakeBackend>(cold       ? desktop_with_windows()
                                                     : multiple ? desktop_with_windows({existing, extra})
                                                                : desktop_with_windows({existing}));
        auto *controlled = backend.get();
        controlled->ignore_placement = mode == "ignored";
        bool launched = false;
        int other = 0;
        WorkspaceCoordinator runs(
            std::move(backend),
            [&](const auto &, const auto &, bool, quint64, const auto &, const auto &) {
                launched = true;
                return 16;
            },
            [&](const auto &) {
                ++other;
                return mode != "mixed";
            },
            cold || mode == "same-window" ? 12000 : 600, nullptr, mode == "recheck" ? 350 : 30000);
        auto item = app_item();
        item.reuse_existing = false;
        item.browser_set =
            mode == "private" ? workspace_browser_set{true, {first}} : workspace_browser_set{false, {first, second}};
        if (placement)
            item.placement = workspace_placement{"primary", {0.5, 0, 0.5, 1}};
        workspace_item next;
        next.kind = workspace_item_kind::url;
        next.target = "https://example.org/next";
        const auto id = runs.prepare({1, "123", {item, next}}, {browser});
        QTRY_VERIFY(runs.awaiting_confirmation());
        QVERIFY(runs.start(id));
        QTRY_VERIFY(launched);
        auto forwarded = existing;
        forwarded.handle = 2;
        if (mode == "same-window") {
            existing.title = "Page";
            controlled->windows({existing});
            runs.launch_finished({16, "workspace_launch", operation_state::completed, {}}, existing.pid + 1);
            QTRY_COMPARE_WITH_TIMEOUT(other, 1, 2500);
            const auto &step = runs.report().front();
            QCOMPARE(step.state, workspace_step_state::opened);
            QVERIFY(step.checking_tabs && !step.tabs_observed);
            QVERIFY(!step.placement_attempted && step.window_ms < 0);
            QCOMPARE(controlled->placement_count.load(), 0);
            runs.cancel();
            return;
        }
        if (cold) {
            runs.launch_finished({16, "workspace_launch", operation_state::completed, {}}, forwarded.pid);
            ++extra.pid;
            controlled->windows({extra});
            QTest::qWait(1600);
            controlled->windows({extra, forwarded});
            QTRY_COMPARE(other, 1);
            QVERIFY(runs.report().front().placement_verified);
            QCOMPARE(runs.report().front().state, workspace_step_state::positioned);
            return;
        }
        if (mode == "foreign")
            ++forwarded.process_birth;
        controlled->windows(multiple || mode == "ambiguous" ? QVector<workspace_window>{forwarded, extra, existing}
                                                            : QVector<workspace_window>{existing, forwarded});
        runs.launch_finished({16, "workspace_launch", operation_state::completed, {}}, existing.pid + 1);
        QTRY_COMPARE_WITH_TIMEOUT(other, 1, 1500);
        if (mode == "cancel-late") {
            QVERIFY(runs.report().front().checking_tabs);
            runs.cancel();
            QCOMPARE(runs.outcome(), workspace_outcome::cancelled);
            const auto time = QDateTime::currentMSecsSinceEpoch();
            const auto late = session_window({session_tab(2, second, time), session_tab(3, first, time)});
            QVERIFY(save_session(profile, time, {old_window, late}));
            QTest::qWait(300);
            QCOMPARE(runs.report().front().confirmed_tabs, 0);
            QVERIFY(!runs.report().front().placement_attempted);
            QCOMPARE(controlled->snapshot().windows.back().frame, forwarded.frame);
            return;
        }
        QCOMPARE(runs.active(), mode != "unknown" && mode != "private");
        QVERIFY(!runs.report().front().placement_attempted);
        QCOMPARE(runs.report().front().state, workspace_step_state::opened);
        QCOMPARE(runs.report().front().confirmed_tabs, 0);
        QCOMPARE(runs.report().front().checking_tabs, mode != "unknown" && mode != "private");
        if (!placement)
            QCOMPARE(runs.outcome(), mode == "private"   ? workspace_outcome::completed
                                     : mode == "unknown" ? workspace_outcome::partial
                                                         : workspace_outcome::none);
        if (mode == "partial" || mode == "recheck") {
            QVERIFY(!runs.prepare({1, "123", {item, next}}, {browser}));
            if (mode == "partial") {
                const auto time = QDateTime::currentMSecsSinceEpoch();
                const auto partial = session_window({session_tab(2, second, time)});
                QVERIFY(save_session(profile, time, {old_window, partial}));
                QTRY_COMPARE(runs.report().front().confirmed_tabs, 1);
                QVERIFY(runs.report().front().checking_tabs);
                QVERIFY(!runs.report().front().placement_attempted);
                QCOMPARE(runs.outcome(), workspace_outcome::none);
            } else {
                QTRY_COMPARE(runs.outcome(), workspace_outcome::partial);
                QVERIFY(!runs.diagnostics()["steps"].toArray().first().toObject().contains("confirmed_tabs"));
                QVERIFY(runs.can_recheck_tabs());
                launched = false;
                runs.recheck_tabs();
                QVERIFY(runs.active());
            }
        }
        const auto now = QDateTime::currentMSecsSinceEpoch();
        if (mode == "changed" || mode == "moved") {
            if (mode == "changed")
                forwarded.handle = 8;
            else
                forwarded.frame.translate(30, 25);
            controlled->windows({existing, forwarded});
        }
        const auto new_window = session_window({session_tab(2, second, now), session_tab(3, first, now)});
        if (multiple) {
            const auto prior = session_window({session_tab(4, first, now), session_tab(5, second, now)});
            const auto incomplete = session_window({session_tab(2, second, now)});
            QVERIFY(save_session(profile, now, {prior, mode == "old" ? incomplete : new_window, old_window}));
        } else {
            QVERIFY(save_session(profile, now, {old_window, new_window}));
        }
        if (mode == "superseded") {
            runs.cancel();
            QVERIFY(runs.prepare({2, "Later", {next}}, {}));
            QTRY_VERIFY(runs.awaiting_confirmation());
            runs.cancel();
        }
        const bool can_place =
            placement && (mode == "forwarded" || mode == "third" || mode == "mixed" || mode == "partial");
        if (can_place || mode == "forwarded" || mode == "ignored" || mode == "changed" || mode == "foreign" ||
            mode == "moved" || mode == "recheck") {
            QTRY_VERIFY_WITH_TIMEOUT(!runs.report().front().checking_tabs, 4500);
            QCOMPARE(runs.report().front().confirmed_tabs, 2);
            QCOMPARE(runs.report().front().placement_attempted, can_place || mode == "ignored");
            QCOMPARE(runs.report().front().placement_verified, can_place);
            if (mode == "recheck") {
                QVERIFY(!launched);
                QCOMPARE(other, 1);
            }
            const auto report = runs.diagnostics();
            const auto row = report["steps"].toArray().first().toObject();
            QCOMPARE(row["requested_tabs"].toInteger(), 2);
            QCOMPARE(row["confirmed_tabs"].toInteger(), 2);
            QVERIFY(row["accepted_ms"].toInteger(-1) >= 0);
            QVERIFY(row["tabs_ms"].toInteger(-1) >= row["accepted_ms"].toInteger());
            QVERIFY(!QJsonDocument(report).toJson().contains("example.org"));
            QCOMPARE(runs.outcome(), (!placement || can_place) && mode != "mixed" ? workspace_outcome::completed
                                                                                  : workspace_outcome::partial);
            if (can_place) {
                QCOMPARE(runs.report().front().state, workspace_step_state::positioned);
                QVERIFY(!runs.report().front().detail.contains("Could not identify"));
            }
            const auto expected = can_place ? QRect(500, 0, 500, 800) : forwarded.frame;
            for (const auto &candidate : controlled->snapshot().windows)
                QCOMPARE(candidate.frame, candidate.handle == forwarded.handle ? expected : existing.frame);
        } else {
            QTest::qWait(900);
            QCOMPARE(runs.report().front().confirmed_tabs, mode == "old" ? 1 : 0);
            for (const auto &candidate : controlled->snapshot().windows)
                QCOMPARE(candidate.frame, existing.frame);
        }
        QVERIFY(!runs.report().front().detail.contains(first));
    }

    void chromium_checks_tabs_in_one_new_window_data() {
        QTest::addColumn<QString>("family");
        QTest::addColumn<QString>("mode");
        QTest::newRow("chrome-two-sets-one-flush") << QString("chrome") << QString("batch");
        QTest::newRow("chrome-two-sets-moved-tabs") << QString("chrome") << QString("batch-old");
        QTest::newRow("chrome-forwarded") << QString("chrome") << QString("forwarded");
        QTest::newRow("chrome-same-pid-handoff") << QString("chrome") << QString("same-pid");
        QTest::newRow("chrome-no-pid-handoff") << QString("chrome") << QString("no-pid");
        QTest::newRow("chrome-lagging-baseline") << QString("chrome") << QString("lagging");
        QTest::newRow("chrome-locked-confirm") << QString("chrome") << QString("locked-confirm");
        QTest::newRow("chrome-locked-moved") << QString("chrome") << QString("locked-moved");
        QTest::newRow("chrome-locked-replaced") << QString("chrome") << QString("locked-replaced");
        QTest::newRow("chrome-locked-cancel") << QString("chrome") << QString("locked-cancel");
        QTest::newRow("edge-forwarded") << QString("edge") << QString("forwarded");
        QTest::newRow("brave-forwarded") << QString("brave") << QString("forwarded");
        QTest::newRow("opera-forwarded") << QString("opera") << QString("forwarded");
        QTest::newRow("opera-gx-forwarded") << QString("opera-gx") << QString("forwarded");
        QTest::newRow("cold-rotated-session") << QString("chrome") << QString("cold");
        QTest::newRow("old-tabs-moved") << QString("chrome") << QString("moved");
        QTest::newRow("links-in-two-windows") << QString("chrome") << QString("split");
        QTest::newRow("incomplete-duplicates") << QString("chrome") << QString("duplicate");
        QTest::newRow("complete-duplicates") << QString("chrome") << QString("complete-duplicate");
        QTest::newRow("torn-session") << QString("chrome") << QString("torn");
        QTest::newRow("short-selection") << QString("chrome") << QString("short-selection");
        QTest::newRow("short-navigation") << QString("chrome") << QString("short-navigation");
        QTest::newRow("ambiguous-profile") << QString("chrome") << QString("ambiguous");
        QTest::newRow("explicit-profile") << QString("chrome") << QString("explicit");
        QTest::newRow("popup-not-normal") << QString("chrome") << QString("popup");
        QTest::newRow("private-no-check") << QString("edge") << QString("private");
        QTest::newRow("stale-session") << QString("chrome") << QString("stale");
        QTest::newRow("encrypted-newer-session") << QString("opera") << QString("encrypted");
    }

    void chromium_checks_tabs_in_one_new_window() {
        QFETCH(QString, family);
        QFETCH(QString, mode);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        auto browser = application();
        QString root;
#ifdef Q_OS_WIN
        const char *variable = family.startsWith("opera") ? "APPDATA" : "LOCALAPPDATA";
        root = directory.filePath(family == "edge"       ? "Microsoft/Edge/User Data"
                                  : family == "brave"    ? "BraveSoftware/Brave-Browser/User Data"
                                  : family == "opera"    ? "Opera Software/Opera Stable"
                                  : family == "opera-gx" ? "Opera Software/Opera GX Stable"
                                                         : "Google/Chrome/User Data");
        browser.path = directory.filePath(family == "edge"       ? "msedge.exe"
                                          : family == "opera-gx" ? "Opera GX/opera.exe"
                                                                 : family + ".exe");
#else
        const char *variable = "XDG_CONFIG_HOME";
        root = directory.filePath(family == "chrome"  ? "google-chrome"
                                  : family == "edge"  ? "microsoft-edge"
                                  : family == "brave" ? "BraveSoftware/Brave-Browser"
                                                      : family);
        browser.path = directory.filePath("bin/" + (family == "edge" ? QStringLiteral("msedge") : family));
#endif
        const auto restore = qScopeGuard([&, previous = qgetenv(variable)] {
            if (previous.isNull())
                qunsetenv(variable);
            else
                qputenv(variable, previous);
        });
        QVERIFY(qputenv(variable, QFile::encodeName(directory.path())));
        QVERIFY(QDir().mkpath(QFileInfo(browser.path).absolutePath()));
        QVERIFY(QFile::copy(application().path, browser.path));
        QCOMPARE(Application::browser_family(browser), family);
        const auto legacy = family == "opera-gx";
        const auto profile = legacy ? root : root + "/Default";
        QVERIFY(QDir().mkpath(profile + "/Sessions"));
        if (!legacy) {
            QFile config(root + "/Local State");
            QVERIFY(config.open(QIODevice::WriteOnly));
            auto cache = QJsonObject{{"Default", QJsonObject{}}};
            if (mode == "ambiguous" || mode == "explicit") {
                QVERIFY(QDir().mkpath(root + "/Profile 1"));
                cache["Profile 1"] = QJsonObject{};
            }
            QVERIFY(config.write(QJsonDocument(QJsonObject{{"profile", QJsonObject{{"info_cache", cache}}}}).toJson()) >
                    0);
        }
        const auto save = [&](const QString &file, const QByteArray &bytes) {
            QFile out(profile + "/Sessions/" + file);
            return out.open(QIODevice::WriteOnly) && out.write(bytes) == bytes.size();
        };
        const QByteArray a = "https://example.org/a?q=1", b = "https://example.org/b#top";
        const auto old_window = chromium_window_fixture(1, 10, {a});
        const auto locked = mode.startsWith("locked-");
        if (!locked)
            QVERIFY(save("Session_100", old_window));
        if (mode.startsWith("batch")) {
            check_browser_sets(browser, mode, [&](const QStringList &left, const QStringList &right) {
                const auto first = chromium_window_fixture(2, 20, {left[0].toUtf8(), left[1].toUtf8()});
                const auto second =
                    chromium_window_fixture(3, mode == "batch-old" ? 10 : 30, {right[0].toUtf8(), right[1].toUtf8()});
                return save("Session_100", old_window + first.mid(8) + second.mid(8));
            });
            return;
        }
        auto existing = window();
        existing.executable = browser.path;
        const auto cold = mode == "cold";
        const auto privacy = mode == "private";
        auto backend = std::make_unique<FakeBackend>(cold ? desktop_with_windows() : desktop_with_windows({existing}));
        auto *controlled = backend.get();
        auto unflushed = existing;
        unflushed.handle = 3;
        if (mode == "lagging")
            controlled->windows({existing, unflushed});
        bool launched = false;
        int other = 0;
        WorkspaceCoordinator runs(
            std::move(backend),
            [&](const auto &, const auto &, bool, quint64, const auto &, const auto &) {
                launched = true;
                return 16;
            },
            [&](const auto &) {
                ++other;
                return true;
            },
            2500);
        auto item = app_item();
        item.reuse_existing = false;
        item.browser_set = workspace_browser_set{
            privacy, {QString::fromLatin1(a), QString::fromLatin1(mode.endsWith("duplicate") ? a : b)}};
        if (mode == "explicit")
            item.launch_profile = "profile:Default";
        if (!privacy && !cold)
            item.placement = workspace_placement{"primary", {0.5, 0, 0.5, 1}};
        workspace_item next;
        next.kind = workspace_item_kind::url;
        next.target = "https://example.org/next";
        const auto id = runs.prepare({1, "123", {item, next}}, {browser});
        QTRY_VERIFY(runs.awaiting_confirmation());
        QVERIFY(runs.start(id));
        QTRY_VERIFY(launched);
        auto forwarded = existing;
        forwarded.handle = 2;
        if (locked)
            forwarded.title = "Fixture browser";
        controlled->windows(mode == "lagging" ? QVector<workspace_window>{existing, unflushed, forwarded}
                            : cold            ? QVector<workspace_window>{forwarded}
                                              : QVector<workspace_window>{existing, forwarded});
        runs.launch_finished({16, "workspace_launch", operation_state::completed, {}}, mode == "no-pid" ? 0
                                                                                       : mode == "same-pid"
                                                                                           ? existing.pid
                                                                                           : existing.pid + 1);
        QTRY_COMPARE_WITH_TIMEOUT(other, 1, 1200);
        if (locked) {
            QTRY_VERIFY(!runs.active());
            QVERIFY(!runs.report().front().placement_attempted);
            QVERIFY(runs.can_review_placement(0));
            int confirmations = 0;
            runs.review_placement(0, [&](const auto &, const auto &, const auto &, bool) {
                ++confirmations;
                return false;
            });
            QTRY_VERIFY(!runs.active());
            QCOMPARE(confirmations, 1);
            QCOMPARE(controlled->snapshot().windows.back().frame, forwarded.frame);
            QVERIFY(runs.can_review_placement(0));
            bool exact = false;
            runs.review_placement(
                0, [&](const workspace_window &candidate, const QString &monitor, const QRect &frame, bool maximized) {
                    ++confirmations;
                    exact = same_workspace_window(candidate, forwarded) && monitor == "primary" &&
                            frame == QRect(500, 0, 500, 800) && !maximized;
                    if (mode == "locked-moved")
                        forwarded.frame.translate(30, 40);
                    if (mode == "locked-replaced")
                        ++forwarded.process_birth;
                    if (mode == "locked-cancel")
                        runs.cancel();
                    controlled->windows({existing, forwarded});
                    return true;
                });
            QTRY_VERIFY(!runs.active());
            QCOMPARE(confirmations, 2);
            QVERIFY(exact);
            const auto placed = mode == "locked-confirm";
            QCOMPARE(runs.report().front().placement_approved, placed);
            QCOMPARE(runs.report().front().placement_verified, placed);
            QVERIFY(!runs.can_review_placement(0));
            QVERIFY(runs.report().front().browser_tabs_unconfirmed);
            QVERIFY(!runs.report().front().tabs_observed);
            QCOMPARE(runs.outcome(),
                     mode == "locked-cancel" ? workspace_outcome::cancelled : workspace_outcome::partial);
            QCOMPARE(controlled->snapshot().windows.front().frame, existing.frame);
            QCOMPARE(controlled->snapshot().windows.back().frame, placed ? QRect(500, 0, 500, 800) : forwarded.frame);
            QCOMPARE(other, 1);
            return;
        }
        if (mode == "same-pid") {
            QVERIFY(runs.report().front().checking_tabs);
            QVERIFY(!runs.report().front().placement_attempted);
            QCOMPARE(controlled->snapshot().windows.back().frame, forwarded.frame);
        }
        const auto confirm = mode == "forwarded" || mode == "same-pid" || mode == "no-pid" || mode == "explicit" ||
                             mode == "complete-duplicate" || cold;
        const auto bytes = chromium_window_fixture(
            2, mode == "moved" ? 10 : 20,
            mode == "split" ? QList<QByteArray>{a} : QList<QByteArray>{a, mode == "complete-duplicate" ? a : b},
            mode == "popup" ? 1 : 0);
        auto fresh = cold ? bytes : old_window + bytes.mid(8);
        if (mode == "split")
            fresh += chromium_window_fixture(3, 30, {b}).mid(8);
        if (mode == "torn")
            fresh.append(char{12});
        // Complete outer frames, but missing selection index or navigation strings.
        if (mode == "short-selection")
            fresh += QByteArray::fromHex("05000714000000");
        if (mode == "short-navigation")
            fresh += QByteArray::fromHex("0d0006080000001400000000000000");
        if (mode == "encrypted")
            QVERIFY(save("Session_200", QByteArray::fromHex("534e5353050000000102")));
        if (mode != "stale")
            QVERIFY(save(cold ? "Session_200" : "Session_100", fresh));
        if (confirm) {
            QVERIFY(runs.report().front().checking_tabs);
            QTRY_COMPARE_WITH_TIMEOUT(runs.report().front().confirmed_tabs, 2, 4000);
            QVERIFY(!runs.report().front().browser_tabs_unconfirmed);
        } else {
            if (privacy || mode == "ambiguous" || mode == "lagging")
                QVERIFY(!runs.report().front().checking_tabs);
            if (mode == "lagging") {
                QCOMPARE(runs.outcome(), workspace_outcome::partial);
                QVERIFY(!runs.report().front().tabs_observed);
            }
            QTest::qWait(750);
            QCOMPARE(runs.report().front().confirmed_tabs, mode == "duplicate" ? 1 : 0);
            QCOMPARE(runs.report().front().browser_tabs_unconfirmed, !privacy);
        }
        QTRY_COMPARE_WITH_TIMEOUT(runs.report().front().placement_verified, confirm && !cold, 3000);
        QCOMPARE(runs.report().front().placement_attempted, confirm && !cold);
        QCOMPARE(controlled->snapshot().windows.front().frame, existing.frame);
        QVERIFY(!runs.report().front().detail.contains(QString::fromLatin1(a)));
    }

    void firefox_requires_fresh_complete_unambiguous_evidence() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QVERIFY(QDir().mkpath(directory.filePath("sessionstore-backups")));
        const QString a = "https://example.org/a?q=1";
        const QString b = "https://example.org/b#top";
        const auto cold = foradeck::begin_firefox_tab_check(directory.path());
        QVERIFY(cold.has_value());
        const auto old_window = session_window({session_tab(1, a, 10)});
        QVERIFY(save_session(directory.path(), 100, {old_window}));
        const auto before = foradeck::begin_firefox_tab_check(directory.path());
        QVERIFY(before.has_value());
        const auto first = session_tab(2, a, 202);
        const auto second = session_tab(3, b, 203);
        auto both = session_window({first, second});
        const auto found = [&](const QStringList &urls) { return foradeck::firefox_tabs_found(*before, urls, 200); };
        QVERIFY(save_session(directory.path(), 205, {both}));
        QVERIFY(foradeck::firefox_tabs_found(*cold, {a, b}, 1));
        QVERIFY(!foradeck::firefox_tabs_found(*cold, {a, b}, 200));
        QVERIFY(save_session(directory.path(), 205, {old_window, both}));
        QVERIFY(found({a, b}));
        QVERIFY(!found({a, a}));
        QVERIFY(!found({a, "https://example.org/b"}));
        QVERIFY(!found({"https://example.org/a?q=2", b}));
        QVERIFY(save_session(directory.path(), 205, {old_window, session_window({first, session_tab(4, a, 202)})}));
        QVERIFY(found({a, a}));
        QVERIFY(save_session(directory.path(), 205, {old_window, session_window({second})}));
        QVERIFY(!found({a, b}));
        QVERIFY(save_session(directory.path(), 205, {session_window({first, second})}));
        QVERIFY(!found({a, b}));
        QVERIFY(save_session(directory.path(), 205, {old_window, both, session_window({session_tab(4, b, 201)})}));
        QVERIFY(!found({a, b}));
        QVERIFY(save_session(directory.path(), 205, {old_window, session_window({session_tab(2, a, 20), second})}));
        QVERIFY(!found({a, b}));
        QVERIFY(save_session(directory.path(), 199, {old_window, both}));
        QVERIFY(!found({a, b}));
        auto tab_without_id = first;
        tab_without_id.insert("entries", QJsonArray{QJsonObject{{"url", a}}});
        QVERIFY(save_session(directory.path(), 205, {old_window, session_window({tab_without_id, second})}));
        QVERIFY(!found({a, b}));
        both.insert("isPrivate", true);
        QVERIFY(save_session(directory.path(), 205, {old_window, both}));
        QVERIFY(!found({a, b}));
    }

    void typed_resource_open() {
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        QList<QUrl> urls;
        auto backend = std::make_unique<FakeBackend>(workspace_desktop{});
        WorkspaceCoordinator runs(std::move(backend), {}, [&](const QUrl &url) {
            urls.append(url);
            return url.isLocalFile();
        });
        workspace_item file;
        file.kind = workspace_item_kind::file;
        file.target = temp.filePath("actual file.pdf");
        QFile document(file.target);
        QVERIFY(document.open(QIODevice::WriteOnly));
        document.close();
        auto missing = file;
        missing.target = temp.filePath("missing.txt");
        workspace_item folder;
        folder.kind = workspace_item_kind::folder;
        folder.target = temp.path();
        workspace_item url;
        url.kind = workspace_item_kind::url;
        url.target = "https://example.org/path?q=1";
        const auto id = runs.prepare({1, "Work", {file, missing, folder, url}}, {});
        QTRY_VERIFY(runs.awaiting_confirmation());
        QVERIFY(urls.isEmpty());
        runs.start(id);
        QTRY_COMPARE(runs.outcome(), workspace_outcome::partial);
        QCOMPARE(urls,
                 QList<QUrl>({QUrl::fromLocalFile(file.target), QUrl::fromLocalFile(folder.target), QUrl(url.target)}));
        QCOMPARE(runs.report()[0].state, workspace_step_state::opened);
        QCOMPARE(runs.report()[0].detail, QString("The system accepted the request. Opening remains unconfirmed."));
        QCOMPARE(runs.report()[1].state, workspace_step_state::skipped);
        QCOMPARE(runs.report()[2].state, workspace_step_state::opened);
        QCOMPARE(runs.report()[3].state, workspace_step_state::failed);
    }
};

QTEST_GUILESS_MAIN(WorkspacesTest)
#include "workspaces_test.moc"
