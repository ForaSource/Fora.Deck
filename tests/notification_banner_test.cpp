#include <QDir>
#include <QProgressBar>
#include <QTemporaryDir>
#include <QTextCursor>
#include <QTextDocument>
#include <QToolButton>
#include <QtTest>

#include "DiscoveryWatch.h"
#include "NotificationBanner.h"

namespace desktop_platform {
bool animations_enabled() {
    return false;
}
}

class NotificationBannerTest : public QObject {
    Q_OBJECT
private slots:
    void deferred_undo_is_announced_once_with_the_other_changes() {
        DiscoveryInbox inbox;
        inbox.reset();
        inbox.set_playing(true);
        inbox.defer_undo(true);
        inbox.library_changed(0, 3);
        QVERIFY(!inbox.take_notice());
        inbox.set_playing(false);
        const auto removed = inbox.take_notice();
        QVERIFY(removed.undo);
        QCOMPARE(removed.updated, 0);
        QCOMPARE(removed.pending, 0);
        QVERIFY(!inbox.take_notice());

        inbox.set_playing(true);
        inbox.defer_undo(true);
        inbox.library_changed(2, 1);
        app_record program;
        program.path = "editor.exe";
        inbox.reconcile(discovery_group::applications, {}, {program}, {}, true);
        QVERIFY(!inbox.take_notice());
        inbox.set_playing(false);
        const auto combined = inbox.take_notice();
        QVERIFY(combined.undo);
        QCOMPARE(combined.pending, 1);
        QCOMPARE(combined.updated, 2);
        QVERIFY(!inbox.take_notice());

        inbox.set_playing(true);
        inbox.defer_undo(true);
        inbox.library_changed(0, 1);
        inbox.defer_undo(false);
        inbox.set_playing(false);
        QVERIFY(!inbox.take_notice());
        inbox.defer_undo(true);
        inbox.reset();
        QVERIFY(!inbox.take_notice());
    }

    void installation_banner_waits_for_game_and_dismissal_keeps_the_review() {
        DiscoveryInbox inbox;
        const auto revision = inbox.reset();
        inbox.set_playing(true);
        for (int i = 0; i < 10; ++i)
            inbox.changed(revision, discovery_group::applications);
        app_record program;
        program.path = QDir::current().absoluteFilePath("fixture/editor.exe");
        auto shortcut = program;
        shortcut.discovery_source = "Editor.lnk";
        inbox.reconcile(inbox.take_changes(false), {}, {program, shortcut}, {}, true);
        QCOMPARE(inbox.pending().size(), 1);
        QVERIFY(!inbox.take_notice());
        inbox.set_playing(false);
        QVERIFY(inbox.take_notice());
        QVERIFY(!inbox.take_notice());

        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        QSettings settings(profile.filePath("settings.ini"), QSettings::IniFormat);
        NotificationBanner banner(settings);
        banner.show_message("New applications: 1", {}, "Review changes");
        auto *dismiss = banner.findChild<QToolButton *>("notification_dismiss");
        QVERIFY(dismiss);
        dismiss->click();
        QVERIFY(!banner.isVisible());
        QCOMPARE(inbox.pending().size(), 1);
        const auto deferred = inbox.pending().values();
        inbox.reset();
        QVERIFY(inbox.pending().isEmpty());
        inbox.reset(deferred);
        QCOMPARE(inbox.pending().size(), 1);
        QVERIFY(!inbox.take_notice());
    }

    void dismiss_and_replace_message() {
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        QSettings settings(profile.filePath("settings.ini"), QSettings::IniFormat);
        NotificationBanner banner(settings);
        QVERIFY(!banner.isVisible());
        banner.show_message("Scan finished", "One entry added", "Show details");
        QVERIFY(banner.isVisible());
        const auto progress = banner.findChild<QProgressBar *>("notification_progress");
        QVERIFY(progress);
        QCOMPARE(progress->maximum(), 7000);
        const auto button = banner.findChild<QToolButton *>("notification_dismiss");
        QVERIFY(button);
        QVERIFY(!button->accessibleName().isEmpty());

        QLabel *action_label = nullptr;
        for (auto *label : banner.findChildren<QLabel *>()) {
            if (label->text().contains("Show details"))
                action_label = label;
        }
        QVERIFY(action_label);
        QVERIFY(action_label->textInteractionFlags().testFlag(Qt::LinksAccessibleByKeyboard));
        QTextDocument message;
        message.setHtml(action_label->text());
        const auto link = message.find("Show details").charFormat();
        QVERIFY(link.isAnchor());
        QVERIFY(!link.anchorHref().isEmpty());
        int activations = 0;
        banner.activated = [&] { ++activations; };
        // Native focus traversal depends on the window manager. Exercise the label-to-banner connection directly.
        action_label->linkActivated(link.anchorHref());
        QCOMPARE(activations, 1);

        banner.show_message("Index ready", {}, {}, false);
        QCOMPARE(action_label->textFormat(), Qt::PlainText);
        QCOMPARE(action_label->text(), QString("Index ready"));
        QTest::mouseClick(button, Qt::LeftButton);
        QVERIFY(!banner.isVisible());
        QCOMPARE(activations, 1);
    }

    void countdown_waits_until_parent_is_visible() {
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        QSettings settings(profile.filePath("settings.ini"), QSettings::IniFormat);
        QWidget parent;
        NotificationBanner banner(settings, 0, 40, &parent);
        banner.show_message("Short notice");
        // Give an incorrectly running countdown time to expire while the window is hidden.
        QTest::qWait(120);
        parent.show();
        QVERIFY(banner.isVisible());
        QTRY_VERIFY(!banner.isVisible());
    }
};

QTEST_MAIN(NotificationBannerTest)
#include "notification_banner_test.moc"
