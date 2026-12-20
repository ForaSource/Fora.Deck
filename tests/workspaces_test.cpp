#include <mutex>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include "Application.h"
#include "browser_session_fixture.h"
#include "WorkspaceCoordinator.h"

namespace {
class FakeBackend final : public WorkspaceWindowBackend {
    std::mutex lock;
    workspace_desktop desktop;

public:
    bool ignore_placement = false;
    explicit FakeBackend(workspace_desktop desktop) : desktop(std::move(desktop)) {}
    void windows(QVector<workspace_window> windows) {
        std::scoped_lock guard(lock);
        desktop.windows = std::move(windows);
    }
    workspace_desktop snapshot() override {
        std::scoped_lock guard(lock);
        return desktop;
    }
    bool activate(const workspace_window &window) override {
        std::scoped_lock guard(lock);
        return std::ranges::any_of(desktop.windows,
                                   [&](const auto &candidate) { return same_workspace_window(window, candidate); });
    }
    bool place(const workspace_window &window, const QRect &frame, const bool maximized) override {
        std::scoped_lock guard(lock);
        if (ignore_placement)
            return true;
        for (auto &candidate : desktop.windows)
            if (same_workspace_window(window, candidate)) {
                candidate.frame = frame;
                candidate.maximized = maximized;
                return true;
            }
        return false;
    }
};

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
    QTRY_VERIFY(!runs.active());
    QCOMPARE(runs.outcome(), workspace_outcome::partial);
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
        runs.start(id);
        QTRY_COMPARE(runs.outcome(), workspace_outcome::failed);
        QCOMPARE(runs.report().front().state, workspace_step_state::skipped);
        QCOMPARE(launches, 0);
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
        QVERIFY(runs.start(id));
        QTRY_COMPARE(runs.outcome(), workspace_outcome::failed);
        QCOMPARE(runs.report().front().state, workspace_step_state::skipped);
        QCOMPARE(launches, 0);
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
            cold ? 12000 : 600);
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
        QVERIFY(!runs.active());
        QVERIFY(!runs.report().front().placement_attempted);
        QCOMPARE(runs.report().front().state, workspace_step_state::opened);
        QCOMPARE(runs.report().front().confirmed_tabs, 0);
        QCOMPARE(runs.report().front().checking_tabs, mode != "unknown" && mode != "private");
        if (!placement)
            QCOMPARE(runs.outcome(), mode == "private" ? workspace_outcome::completed : workspace_outcome::partial);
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
            QVERIFY(runs.prepare({2, "Later", {next}}, {}));
            QTRY_VERIFY(runs.awaiting_confirmation());
            runs.cancel();
        }
        const bool can_place = placement && (mode == "forwarded" || mode == "third" || mode == "mixed");
        if (can_place || mode == "forwarded" || mode == "ignored" || mode == "changed" || mode == "foreign" ||
            mode == "moved") {
            QTRY_VERIFY_WITH_TIMEOUT(!runs.report().front().checking_tabs, 4500);
            QCOMPARE(runs.report().front().confirmed_tabs, 2);
            QCOMPARE(runs.report().front().placement_attempted, can_place || mode == "ignored");
            QCOMPARE(runs.report().front().placement_verified, can_place);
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
            QCOMPARE(runs.report().front().confirmed_tabs, 0);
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
        controlled->windows(cold ? QVector<workspace_window>{forwarded}
                                 : QVector<workspace_window>{existing, forwarded});
        runs.launch_finished({16, "workspace_launch", operation_state::completed, {}}, existing.pid + 1);
        QTRY_COMPARE_WITH_TIMEOUT(other, 1, 1200);
        const auto confirm = mode == "forwarded" || mode == "explicit" || mode == "complete-duplicate" || cold;
        const auto bytes = chromium_window_fixture(
            2, mode == "moved" ? 10 : 20,
            mode == "split" ? QList<QByteArray>{a} : QList<QByteArray>{a, mode == "complete-duplicate" ? a : b},
            mode == "popup" ? 1 : 0);
        auto fresh = cold ? bytes : old_window + bytes.mid(8);
        if (mode == "split")
            fresh += chromium_window_fixture(3, 30, {b}).mid(8);
        if (mode == "torn")
            fresh.append(char{12});
        if (mode == "encrypted")
            QVERIFY(save("Session_200", QByteArray::fromHex("534e5353050000000102")));
        if (mode != "stale")
            QVERIFY(save(cold ? "Session_200" : "Session_100", fresh));
        if (confirm) {
            QVERIFY(runs.report().front().checking_tabs);
            QTRY_COMPARE_WITH_TIMEOUT(runs.report().front().confirmed_tabs, 2, 4000);
            QVERIFY(!runs.report().front().browser_tabs_unconfirmed);
        } else {
            if (privacy || mode == "ambiguous")
                QVERIFY(!runs.report().front().checking_tabs);
            QTest::qWait(750);
            QCOMPARE(runs.report().front().confirmed_tabs, 0);
            QCOMPARE(runs.report().front().browser_tabs_unconfirmed, !privacy);
        }
        QTRY_COMPARE_WITH_TIMEOUT(runs.report().front().placement_verified, confirm && !cold, 3000);
        QCOMPARE(runs.report().front().placement_attempted, confirm && !cold);
        QCOMPARE(controlled->snapshot().windows.front().frame, existing.frame);
        QVERIFY(!runs.report().front().detail.contains(QString::fromLatin1(a)));
    }

    void firefox_requires_fresh_complete_unambiguous_evidence() {
        QTemporaryDir directory;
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
