#include <functional>
#include <QBuffer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QScopedValueRollback>
#include <QTemporaryDir>
#include <QtTest>

#include "GithubTokenStore.h"
#include "ProfileSettings.h"
#include "UpdateChecker.h"

// The offline checker test never invokes OS installation. Keep platform side effects outside this target.
namespace desktop_platform {
#ifdef Q_OS_WIN
struct installer_fixture {
    bool launch = false;
    bool locked = true;
    QString path;
    bool folder_locked = false;
    bool file_present = true;
    QByteArray identity = QByteArray(64, 'f');
    QByteArray digest;
    QStringList events;
};
static installer_fixture *fixture = nullptr;

QByteArray update_installer_identity(QFile &installer) {
    if (!fixture || !installer.isOpen())
        return {};
    fixture->path = installer.fileName();
    fixture->events.append(installer.isWritable() ? "verified" : "rechecked");
    return fixture->identity;
}
bool remove_update_installer(const QString &path, const QByteArray &identity, const QByteArray &digest) {
    if (!fixture)
        return false;
    fixture->events.append("retry");
    if (path != fixture->path || identity.last(32) != fixture->identity.last(32))
        return false;
    if (fixture->file_present) {
        if (identity != fixture->identity || digest != fixture->digest || fixture->locked)
            return false;
        fixture->file_present = false;
        fixture->events.append("file removed");
    }
    if (fixture->folder_locked)
        return false;
    fixture->events.append("released");
    return true;
}
#endif
bool installed_for_updates() {
#ifdef Q_OS_WIN
    return fixture != nullptr;
#else
    return false;
#endif
}
bool start_update_installer(const QString &path, QString &) {
#ifdef Q_OS_WIN
    if (fixture && fixture->path == path) {
        const auto folder = QFileInfo(path).dir();
        const auto ledger = QFileInfo(folder.absolutePath()).dir().filePath("update-cleanup.ini");
        QSettings pending(ledger, QSettings::IniFormat);
        pending.sync();
        if (!QFileInfo(ledger).isFile() || pending.status() != QSettings::NoError ||
            pending.value(folder.dirName()).toByteArray() != fixture->identity + fixture->digest)
            return false;
        fixture->events.append("handoff");
        return fixture->launch;
    }
#else
    Q_UNUSED(path)
#endif
    return false;
}
}

namespace {
class TestCredentials final : public GithubTokenStore {
public:
    using GithubTokenStore::GithubTokenStore;
    QHash<QString, QString> entries;
    QStringList requests;
    bool deferred = false;
    std::function<void(bool)> finish;

private:
    void dispatch(operation action, const QString &service, const QString &key, const QString &token) override {
        const auto address = service + "/" + key;
        requests.append(address);
        finish = [this, action, address, token](bool success) {
            if (!success) {
                complete(outcome::failure);
            } else if (action == operation::read) {
                complete(entries.contains(address) ? outcome::success : outcome::missing, entries.value(address));
            } else {
                if (action == operation::write)
                    entries.insert(address, token);
                else
                    entries.remove(address);
                complete(outcome::success);
            }
        };
        if (!deferred)
            finish(true);
    }
};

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
#ifdef Q_OS_WIN
    void installer_receipts_survive_locked_files_and_folders() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ReleaseNetwork network;
        desktop_platform::installer_fixture current;
        QScopedValueRollback use_fixture(desktop_platform::fixture, &current);
        const auto bytes = QByteArray("inert fixture");
        current.digest = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
        const auto deliver = [&](bool success) {
            current.launch = success;
            current.file_present = true;
            UpdateChecker checker(nullptr, &network, directory.path());
            checker.cleanup_job.waitForFinished();
            checker.installer_url = QUrl("https://example.invalid/fixture");
            checker.installer_size = bytes.size();
            checker.installer_digest = current.digest;
            QSignalSpy ready(&checker, &UpdateChecker::installer_ready);
            QVERIFY(checker.download());
            network.requests.last()->finish(200, bytes);
            QCOMPARE(ready.size(), 1);
            QString error;
            QCOMPARE(checker.launch_installer(error), success);
            checker.cancel();
            checker.cleanup_job.waitForFinished();
        };
        const auto reopen = [&] {
            UpdateChecker checker(nullptr, &network, directory.path());
            checker.cleanup_job.waitForFinished();
        };
        current.locked = false;
        deliver(false);
        reopen();
        QCOMPARE(current.events,
                 QStringList({"verified", "rechecked", "handoff", "retry", "file removed", "released"}));
        current.events.clear();
        current.locked = true;
        deliver(true);
        QCOMPARE(current.events, QStringList({"verified", "rechecked", "handoff"}));
        reopen();
        QCOMPARE(current.events.last(), "retry");
        current.locked = false;
        current.identity.fill('x');
        reopen();
        QCOMPARE(current.events.last(), "retry");
        current.identity.fill('f');
        current.folder_locked = true;
        reopen();
        QCOMPARE(current.events.last(), "file removed");
        current.folder_locked = false;
        current.identity.fill('x');
        reopen();
        QCOMPARE(current.events.last(), "retry");
        current.identity.fill('f');
        reopen();
        QCOMPARE(current.events.last(), "released");
        QCOMPARE(current.events.count("file removed"), 1);
        current.events.clear();
        reopen();
        QVERIFY(current.events.isEmpty());
    }

    void untracked_or_replaced_download_never_starts_data() {
        QTest::addColumn<QString>("failure");
        for (const auto *name : {"no-cache", "invalid-cache", "replaced", "missing-id"})
            QTest::newRow(name) << QString::fromLatin1(name);
    }

    void untracked_or_replaced_download_never_starts() {
        QFETCH(QString, failure);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ReleaseNetwork network;
        desktop_platform::installer_fixture current;
        QScopedValueRollback use_fixture(desktop_platform::fixture, &current);
        current.launch = true;
        current.locked = false;
        const auto bytes = QByteArray("inert fixture");
        current.digest = QCryptographicHash::hash(bytes, QCryptographicHash::Sha256);
        UpdateChecker checker(nullptr, &network, directory.path());
        checker.installer_url = QUrl("https://example.invalid/fixture");
        checker.release_url = QUrl("https://github.com/ForaSource/Fora.Deck/releases/tag/v2.0.0");
        checker.installer_size = bytes.size();
        checker.installer_digest = current.digest;
        if (failure == "no-cache")
            checker.cleanup_file.clear();
        if (failure == "invalid-cache")
            checker.cleanup_file = directory.path();
        if (failure == "missing-id")
            current.identity.clear();
        QSignalSpy ready(&checker, &UpdateChecker::installer_ready);
        QVERIFY(checker.download());
        network.requests.last()->finish(200, bytes);
        QCOMPARE(ready.size(), 1);
        if (failure == "replaced")
            current.identity.fill('x');
        QString error;
        QVERIFY(!checker.launch_installer(error));
        checker.cancel();
        checker.cleanup_job.waitForFinished();
        QVERIFY(!error.isEmpty());
        QVERIFY(!checker.available_release_url().isEmpty());
        QVERIFY(!current.events.contains("handoff"));
        QCOMPARE(current.file_present, failure == "replaced" || failure == "missing-id");
    }
#endif
    void copied_migration_keeps_credentials_local_data() {
        QTest::addColumn<QString>("current");
        QTest::addColumn<QString>("previous");
        QTest::newRow("portable") << "data/settings.ini" << "data/settings.ini";
        QTest::newRow("installed") << "Fora.Deck/settings.ini" << "XLibrary/settings.ini";
        QTest::newRow("installed-nested") << "Fora.Deck/settings.ini" << "XLibrary/XLibrary/settings.ini";
    }
    void copied_migration_keeps_credentials_local() {
        QFETCH(QString, current);
        QFETCH(QString, previous);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QSettings original(directory.filePath("A/" + current), QSettings::IniFormat);
        original.setValue(profile_settings::token_marker, true);
        original.setValue(profile_settings::previous_token_profile, directory.filePath("A/" + previous));
        original.sync();
        QCOMPARE(original.status(), QSettings::NoError);
        const auto copy = directory.filePath("B/" + current);
        QVERIFY(QDir().mkpath(QFileInfo(copy).absolutePath()));
        QVERIFY(QFile::copy(original.fileName(), copy));
        QSettings moved(copy, QSettings::IniFormat);
        QSettings migrated_from(directory.filePath("A/" + previous), QSettings::IniFormat);
        TestCredentials first(original);
        TestCredentials second(moved);
        const auto old_address = "XLibrary/" + GithubTokenStore(migrated_from).credential_key();
        const auto new_address = "Fora.Deck/" + second.credential_key();
        QVERIFY(first.has_token());
        QVERIFY(!second.has_token());
        QVERIFY(first.credential_key() != second.credential_key());
        second.entries.insert(old_address, "original");
        QSignalSpy values(&second, &GithubTokenStore::read_finished);
        second.read();
        QCOMPARE(values.size(), 1);
        QVERIFY(values.takeFirst().first().toString().isEmpty());
        QVERIFY(second.requests.isEmpty());
        second.save("replacement");
        QVERIFY(second.has_token());
        QVERIFY(!moved.contains(profile_settings::previous_token_profile));
        second.read();
        QCOMPARE(values.size(), 1);
        QCOMPARE(values.takeFirst().first().toString(), QString("replacement"));
        second.remove();
        QVERIFY(!second.has_token());
        QCOMPARE(second.requests, QStringList({new_address, new_address, new_address}));
        QVERIFY(!second.entries.contains(new_address));
        first.entries = second.entries;
        QSignalSpy existing(&first, &GithubTokenStore::read_finished);
        first.read();
        QCOMPARE(first.requests, QStringList{old_address});
        QCOMPARE(existing.size(), 1);
        QCOMPARE(existing.takeFirst().first().toString(), QString("original"));
    }
    void token_change_outlives_page() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QSettings settings(directory.filePath("settings.ini"), QSettings::IniFormat);
        QObject service;
        TestCredentials store(settings, &service);
        store.deferred = true;
        const auto reopen = [&] { return GithubTokenStore::for_profile(settings, service); };
        QSignalSpy errors(&store, &GithubTokenStore::failed);
        {
            QObject page;
            auto *tokens = reopen();
            QCOMPARE(tokens, static_cast<GithubTokenStore *>(&store));
            connect(tokens, &GithubTokenStore::changed, &page, [] { QFAIL("Closed page received a result"); });
            tokens->save("fixture");
        }
        QVERIFY(reopen()->is_busy());
        QVERIFY(!reopen()->pending_message().isEmpty());
        QVERIFY(GithubTokenStore::pending_changes(settings));
        reopen()->remove();
        QCOMPARE(store.requests.size(), 1);
        store.finish(true);
        QVERIFY(reopen()->has_token());
        QVERIFY(!reopen()->is_busy());
        QVERIFY(!GithubTokenStore::pending_changes(settings));
        QVERIFY(reopen()->pending_message().isEmpty());
        reopen()->remove();
        QVERIFY(reopen()->is_busy());
        store.finish(false);
        QCOMPARE(errors.size(), 1);
        QVERIFY(!reopen()->pending_message().isEmpty());
        QCOMPARE(reopen()->pending_message(), errors.first().first().toString());
        QVERIFY(reopen()->has_token());
        QVERIFY(!GithubTokenStore::pending_changes(settings));
        reopen()->remove();
        store.finish(true);
        QVERIFY(!reopen()->has_token());
        QVERIFY(reopen()->pending_message().isEmpty());
    }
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
        QCOMPARE(checker.response.capacity(), 0);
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
        QCOMPARE(result.page_size, 2);
        QCOMPARE(UpdateChecker::select_release_page(json({release("0.8.0")}), "0.6.0", "stable", first)
                     .release.value("tag_name")
                     .toString(),
                 "0.8.0");
        // A previous Preview page cannot leak into a Stable selection.
        QVERIFY(UpdateChecker::select_release_page("[]", "0.6.0", "stable", release("0.9.0", true)).release.isEmpty());
    }
    void pagination_uses_the_wire_count_and_releases_the_response() {
        QCoreApplication::setApplicationVersion("1.0.0");
        ReleaseNetwork network;
        UpdateChecker checker(nullptr, &network);
        QSignalSpy updates(&checker, &UpdateChecker::update_available);
        QJsonArray page;
        for (int i = 0; i < 99; ++i)
            page.append(release("v1.0.1"));
        auto full = page;
        full.append(release("v1.2.0"));
        checker.check();
        QCOMPARE(network.requests.size(), 1);
        network.requests.first()->finish(200, json(full));
        QCOMPARE(network.requests.size(), 2);
        QVERIFY(network.requests.last()->url().query().endsWith("page=2"));
        QCOMPARE(checker.response.capacity(), 0);
        QVERIFY(checker.is_busy());
        network.requests.last()->finish(200, json(page));
        QCOMPARE(network.requests.size(), 2);
        QCOMPARE(updates.size(), 1);
        QCOMPARE(checker.available_version(), "v1.2.0");
        QCOMPARE(checker.response.capacity(), 0);
        QVERIFY(!checker.is_busy());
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
