#include <QBuffer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QtTest>

#include "UpdateChecker.h"

// The offline checker test never invokes OS installation. Keep platform side effects outside this target.
namespace desktop_platform {
bool installed_for_updates() {
    return false;
}
bool start_update_installer(const QString &, QString &) {
    return false;
}
}

namespace {
class ReleaseReply final : public QNetworkReply {
public:
    ReleaseReply(const QNetworkRequest &request, QObject *parent) : QNetworkReply(parent) {
        setRequest(request);
        setUrl(request.url());
        open(ReadOnly);
    }
    void finish(int status, const QByteArray &body = {}, const QUrl &redirect = {}) {
        response.setData(body);
        response.open(ReadOnly);
        setAttribute(QNetworkRequest::HttpStatusCodeAttribute, status);
        setAttribute(QNetworkRequest::RedirectionTargetAttribute, redirect);
        if (status >= 400)
            setError(ContentAccessDenied, "rejected");
        setFinished(true);
        emit finished();
    }
    void abort() override { finish(0); }
    qint64 bytesAvailable() const override { return response.bytesAvailable() + QNetworkReply::bytesAvailable(); }

private:
    qint64 readData(char *data, qint64 length) override { return response.read(data, length); }
    QBuffer response;
};

class ReleaseNetwork final : public QNetworkAccessManager {
public:
    QList<ReleaseReply *> requests;
    Operation last_operation = UnknownOperation;

private:
    QNetworkReply *createRequest(Operation operation, const QNetworkRequest &request, QIODevice *) override {
        last_operation = operation;
        auto *reply = new ReleaseReply(request, this);
        requests.append(reply);
        return reply;
    }
};

QJsonObject release(const QString &tag, bool preview = false) {
    return {{"tag_name", tag},
            {"draft", false},
            {"prerelease", preview},
            {"published_at", "2026-11-05T12:00:00Z"},
            {"html_url", "https://github.com/ForaSource/Fora.Deck/releases/tag/" + tag}};
}
QByteArray json(const QJsonArray &releases) {
    return QJsonDocument(releases).toJson();
}
}

class UpdateCheckerTest : public QObject {
    Q_OBJECT
private slots:
    void stable_rate_limit_uses_anonymous_release_redirect() {
        QCoreApplication::setApplicationVersion("1.0.0");
        ReleaseNetwork network;
        UpdateChecker checker(nullptr, &network);
        QSignalSpy updates(&checker, &UpdateChecker::update_available);
        QSignalSpy errors(&checker, &UpdateChecker::failed);
        checker.check("test_token");
        QCOMPARE(network.requests.size(), 1);
        QVERIFY(network.requests.first()->request().hasRawHeader("Authorization"));
        network.requests.first()->finish(403);
        QCOMPARE(network.requests.size(), 2);
        QCOMPARE(network.last_operation, QNetworkAccessManager::HeadOperation);
        const auto request = network.requests.last()->request();
        QCOMPARE(request.url(), QUrl("https://github.com/ForaSource/Fora.Deck/releases/latest"));
        QCOMPARE(request.attribute(QNetworkRequest::RedirectPolicyAttribute).toInt(),
                 int(QNetworkRequest::ManualRedirectPolicy));
        QVERIFY(!request.hasRawHeader("Authorization"));
        QVERIFY(checker.is_busy());
        const QUrl target("https://github.com/ForaSource/Fora.Deck/releases/tag/v1.1.0");
        network.requests.last()->finish(302, {}, target);
        QCOMPARE(updates.size(), 1);
        QVERIFY(errors.isEmpty());
        QCOMPARE(checker.available_version(), "v1.1.0");
        QCOMPARE(checker.available_release_url(), target);
        QVERIFY(!checker.can_install());
        checker.check("test_token");
        QCOMPARE(updates.size(), 2);
        QCOMPARE(network.requests.size(), 2);
    }
    void preview_rate_limit_reads_only_entry_links() {
        QCoreApplication::setApplicationVersion("1.0.0");
        ReleaseNetwork network;
        UpdateChecker checker(nullptr, &network);
        checker.set_channel("preview");
        checker.check();
        QCOMPARE(network.requests.size(), 1);
        network.requests.first()->finish(429);
        QCOMPARE(network.requests.size(), 2);
        QCOMPARE(network.last_operation, QNetworkAccessManager::GetOperation);
        QCOMPARE(network.requests.last()->url(), QUrl("https://github.com/ForaSource/Fora.Deck/releases.atom"));
        network.requests.last()->finish(200, R"(<feed xmlns='http://www.w3.org/2005/Atom'>
            <link rel='alternate' href='https://github.com/ForaSource/Fora.Deck/releases/tag/v4.0.0'/>
            <entry><link rel='alternate' href='https://github.com/ForaSource/Fora.Deck/releases/tag/v1.1.0-rc.2'/>
              <content><link rel='alternate' href='https://github.com/ForaSource/Fora.Deck/releases/tag/v3.0.0'/></content>
            </entry>
            <entry><link rel='alternate' href='https://github.com/ForaSource/Fora.Deck/releases/tag/v1.1.0-rc.11'/></entry>
            <entry><link rel='alternate' href='https://github.com/ForaSource/Fora.Deck/releases/tag/v1.0.0'/></entry>
        </feed>)");
        QCOMPARE(checker.available_version(), "v1.1.0-rc.11");
        QVERIFY(!checker.is_busy());
    }
    void rate_limit_never_downgrades_or_follows_untrusted_redirects() {
        QCoreApplication::setApplicationVersion("1.1.0");
        for (const auto &url : {"https://example.org/ForaSource/Fora.Deck/releases/tag/v2.0.0",
                                "https://github.com/other/Fora.Deck/releases/tag/v2.0.0",
                                "https://github.com/ForaSource/Fora.Deck/releases/tag/v2.0.0?bad=1",
                                "/ForaSource/Fora.Deck/releases/tag/v1.0.0"}) {
            ReleaseNetwork network;
            UpdateChecker checker(nullptr, &network);
            QSignalSpy current(&checker, &UpdateChecker::up_to_date);
            QSignalSpy errors(&checker, &UpdateChecker::failed);
            checker.check();
            QCOMPARE(network.requests.size(), 1);
            network.requests.first()->finish(429);
            QCOMPARE(network.requests.size(), 2);
            network.requests.last()->finish(302, {}, QUrl(url));
            QCOMPARE(current.size(), url[0] == '/' ? 1 : 0);
            QCOMPARE(errors.size(), url[0] == '/' ? 0 : 1);
            QVERIFY(checker.available_release_url().isEmpty());
            QVERIFY(!checker.is_busy());
            QCOMPARE(network.requests.size(), 2);
        }
    }
    void rate_limit_fallback_does_not_repeat_or_hide_bad_credentials() {
        QCoreApplication::setApplicationVersion("1.0.0");
        ReleaseNetwork network;
        UpdateChecker checker(nullptr, &network);
        QSignalSpy errors(&checker, &UpdateChecker::failed);
        checker.check("rejected");
        QCOMPARE(network.requests.size(), 1);
        network.requests.last()->finish(401);
        QCOMPARE(network.requests.size(), 1);
        QCOMPARE(errors.size(), 1);
        checker.check();
        QCOMPARE(network.requests.size(), 2);
        network.requests.last()->finish(403);
        QCOMPARE(network.requests.size(), 3);
        network.requests.last()->finish(429);
        QCOMPARE(network.requests.size(), 3);
        QCOMPARE(errors.size(), 2);
        QVERIFY(!checker.is_busy());
    }
    void channels() {
        const auto releases =
            json({release("0.7.0"), release("0.8.0-rc.1", true), release("0.8.0-beta.2", true), release("0.6.9")});
        const auto stable = UpdateChecker::select_release_page(releases, "0.6.0", "stable");
        QVERIFY(stable.error.isEmpty());
        QCOMPARE(stable.release.value("tag_name").toString(), "0.7.0");
        QVERIFY(stable.update_available);
        const auto preview = UpdateChecker::select_release_page(releases, "0.6.0", "preview");
        QCOMPARE(preview.release.value("tag_name").toString(), "0.8.0-rc.1");
        // GitHub's field, rather than a guessed suffix, defines the channel.
        QCOMPARE(UpdateChecker::select_release_page(json({release("0.9.0", true)}), "0.6.0", "stable").release,
                 QJsonObject{});
        QCOMPARE(UpdateChecker::select_release_page(json({release("0.9.0-rc.1")}), "0.6.0", "stable")
                     .release.value("tag_name")
                     .toString(),
                 "0.9.0-rc.1");
    }
    void semver_data() {
        QTest::addColumn<QString>("older");
        QTest::addColumn<QString>("newer");
        QTest::newRow("rc-final") << "1.0.0-rc.1" << "1.0.0";
        QTest::newRow("numeric") << "1.0.0-beta.2" << "1.0.0-beta.11";
        QTest::newRow("numeric-alpha") << "1.0.0-1" << "1.0.0-alpha";
        QTest::newRow("prefix") << "1.0.0-alpha" << "1.0.0-alpha.1";
        QTest::newRow("large") << "99999999999999999999.0.0" << "100000000000000000000.0.0";
        QTest::newRow("legacy") << "1.0.0-pre-release" << "1.0.0";
    }
    void semver() {
        QFETCH(QString, older);
        QFETCH(QString, newer);
        const auto order = UpdateChecker::compare_release_versions(older, newer);
        QVERIFY(order.has_value());
        QVERIFY(*order < 0);
        QVERIFY(*UpdateChecker::compare_release_versions(newer, older) > 0);
    }
    void no_downgrade() {
        for (const auto &current : {"0.7.0", "0.8.0", "0.9.0-rc.1"})
            QVERIFY(!UpdateChecker::select_release_page(json({release("0.7.0")}), current, "preview").update_available);
        QCOMPARE(*UpdateChecker::compare_release_versions("v1.0.0+one", "1.0.0+two"), 0);
        QVERIFY(!UpdateChecker::compare_release_versions("1.0.0-01", "1.0.0"));
        QVERIFY(!UpdateChecker::compare_release_versions("01.0.0", "1.0.0"));
    }
    void malformed_and_unpublished() {
        for (const auto &input : {QByteArray("{"), QByteArray("{}"), QByteArray("[false]"), QByteArray("[{}]")})
            QVERIFY(!UpdateChecker::select_release_page(input, "0.6.0", "preview").error.isEmpty());
        QVERIFY(!UpdateChecker::select_release_page("[]", "invalid", "stable").error.isEmpty());
        auto draft = release("9.0.0");
        draft["draft"] = true;
        auto unpublished = release("8.0.0");
        unpublished["published_at"] = "";
        QVERIFY(UpdateChecker::select_release_page(json({draft, unpublished, release("unknown")}), "0.6.0", "preview")
                    .release.isEmpty());
        auto unsafe = release("1.0.0");
        unsafe["html_url"] = "https://example.com";
        QVERIFY(!UpdateChecker::select_release_page(json({unsafe}), "0.6.0", "stable").error.isEmpty());
        QVERIFY(UpdateChecker::select_release_page("[]", "0.6.0", "stable").release.isEmpty());
        const auto partial =
            UpdateChecker::select_release_page(json({release("0.7.0"), QJsonObject{}}), "0.6.0", "stable");
        QVERIFY(!partial.error.isEmpty());
        QVERIFY(partial.release.isEmpty());
        QVERIFY(!partial.update_available);
    }
    void pagination_and_ties() {
        const auto first = release("0.7.0");
        const auto result =
            UpdateChecker::select_release_page(json({release("0.7.0"), release("0.6.9")}), "0.6.0", "stable", first);
        QCOMPARE(result.release, first);
        QCOMPARE(UpdateChecker::select_release_page(json({release("0.8.0")}), "0.6.0", "stable", first)
                     .release.value("tag_name")
                     .toString(),
                 "0.8.0");
        // A previous Preview page cannot leak into a Stable selection.
        QVERIFY(UpdateChecker::select_release_page("[]", "0.6.0", "stable", release("0.9.0", true)).release.isEmpty());
    }
    void drafts_with_no_publication_date_do_not_hide_published_releases() {
        const QJsonObject draft{{"draft", true}, {"published_at", QJsonValue::Null}};
        const auto published = release("0.7.0");
        const auto result = UpdateChecker::select_release_page(json({draft, published}), "0.6.0", "stable");
        QVERIFY(result.error.isEmpty());
        QCOMPARE(result.release, published);
        QVERIFY(result.update_available);
    }
    void channel_switch_rejects_reentrant_requests_data() {
        QTest::addColumn<int>("signal");
        QTest::newRow("operation") << 0;
        QTest::newRow("busy") << 1;
        QTest::newRow("cancelled") << 2;
    }
    void channel_switch_rejects_reentrant_requests() {
        QFETCH(int, signal);
        QCoreApplication::setApplicationVersion("0.6.0");
        UpdateChecker checker;
        bool callback_ran = false;
        quint64 check_id = 99;
        quint64 download_id = 99;
        const auto reenter = [&] {
            if (checker.is_busy() || callback_ran)
                return;
            callback_ran = true;
            // Invalid credentials avoid network access even when reproducing the unfixed bug.
            check_id = checker.check("invalid token!");
            download_id = checker.download();
            checker.set_channel("preview");
        };
        if (signal == 0)
            connect(&checker, &UpdateChecker::operation_changed, &checker, reenter);
        else if (signal == 1)
            connect(&checker, &UpdateChecker::busy_changed, &checker, reenter);
        else
            connect(&checker, &UpdateChecker::check_cancelled, &checker, reenter);
        QSignalSpy changed(&checker, &UpdateChecker::channel_changed);
        connect(&checker, &UpdateChecker::check_started, &checker, [&] { checker.set_channel("preview"); });
        checker.check();
        QVERIFY(callback_ran);
        QCOMPARE(check_id, quint64{0});
        QCOMPARE(download_id, quint64{0});
        QCOMPARE(changed.size(), 1);
        QCOMPARE(checker.channel(), "preview");
        QVERIFY(!checker.is_busy());
        QVERIFY(checker.available_version().isEmpty());
        QVERIFY(checker.available_release_url().isEmpty());
        QVERIFY(!checker.can_install());
    }
    void channel_changed_allows_new_request() {
        QCoreApplication::setApplicationVersion("0.6.0");
        UpdateChecker checker;
        quint64 check_id = 0;
        connect(&checker, &UpdateChecker::channel_changed, &checker, [&] {
            QCOMPARE(checker.channel(), "preview");
            check_id = checker.check("invalid token!");
        });
        checker.set_channel("preview");
        QVERIFY(check_id != 0);
        QVERIFY(!checker.is_busy());
    }
    void channel_switch_cancels_check() {
        QCoreApplication::setApplicationVersion("0.6.0");
        UpdateChecker checker;
        QCOMPARE(checker.channel(), "stable");
        QSignalSpy cancelled(&checker, &UpdateChecker::check_cancelled);
        connect(&checker, &UpdateChecker::check_started, &checker, [&] { checker.set_channel("preview"); });
        checker.check(); // Reentrant switch cancels before any network request is made.
        QCOMPARE(cancelled.size(), 1);
        QVERIFY(!checker.is_busy());
        QCOMPARE(checker.channel(), "preview");
        QVERIFY(checker.available_version().isEmpty());
        QVERIFY(!checker.can_install());
        checker.set_channel("unknown");
        QCOMPARE(checker.channel(), "stable");
    }

    void unavailable_installer_and_bad_credentials_allow_retry() {
        QCoreApplication::setApplicationVersion("0.8.0");
        UpdateChecker checker;
        QSignalSpy operations(&checker, &UpdateChecker::operation_changed);
        QSignalSpy errors(&checker, &UpdateChecker::failed);
        QSignalSpy ready(&checker, &UpdateChecker::installer_ready);
        const auto download = checker.download();
        QVERIFY(download != 0);
        QVERIFY(!operations.isEmpty());
        const auto unavailable = operations.last().first().value<operation_result>();
        QCOMPARE(unavailable.id, download);
        QCOMPARE(unavailable.state, operation_state::error);
        QCOMPARE(unavailable.error.source, operation_error_source::platform);
        QString explanation;
        QVERIFY(!checker.launch_installer(explanation));
        QVERIFY(!explanation.isEmpty());
        QVERIFY(!checker.is_busy());

        const auto check = checker.check("invalid token!");
        QVERIFY(check > download);
        const auto invalid = operations.last().first().value<operation_result>();
        QCOMPARE(invalid.id, check);
        QCOMPARE(invalid.state, operation_state::error);
        QCOMPARE(invalid.error.source, operation_error_source::validation);
        QCOMPARE(errors.size(), 2);
        QVERIFY(!checker.is_busy());
        QVERIFY(!checker.can_install());
        QVERIFY(ready.isEmpty());
    }
};
QTEST_GUILESS_MAIN(UpdateCheckerTest)
#include "update_checker_test.moc"
