#include <algorithm>
#include <optional>
#include <QCoreApplication>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QScopedValueRollback>
#include <QSysInfo>
#include <QXmlStreamReader>
#ifdef Q_OS_WIN
#include <QSettings>
#include <QStandardPaths>
#include <QtConcurrentRun>
#endif

#include "ApplicationPaths.h"
#include "PlatformIntegration.h"
#include "UpdateChecker.h"

namespace {
constexpr qint64 metadata_limit = 4 * 1024 * 1024;
constexpr qint64 installer_limit = 512 * 1024 * 1024;
constexpr qint64 anonymous_check_interval = 60000;
constexpr qint64 authenticated_check_interval = 5000;
constexpr auto repository_path = "/ForaSource/Fora.Deck/releases/";
constexpr auto setup_name = "Fora.Deck-setup.exe";

#ifdef Q_OS_WIN
bool update_folder_name(const QString &name) {
    static const QRegularExpression generated_name(R"(\Aforadeck-update-[a-zA-Z0-9]{6}\z)");
    return generated_name.match(name).hasMatch();
}

bool safe_receipt_file(const QString &file) {
    const QFileInfo target(file);
    return !file.isEmpty() && !target.isSymLink() && !target.isJunction() && (!target.exists() || target.isFile());
}

bool record_update(const QString &file, const QString &name, const QByteArray &proof) {
    if (proof.size() != 96 || !update_folder_name(name) || !safe_receipt_file(file))
        return false;
    QSettings pending(file, QSettings::IniFormat);
    pending.sync();
    if (pending.status() != QSettings::NoError ||
        (pending.contains(name) && pending.value(name).toByteArray() != proof))
        return false;
    pending.setValue(name, proof);
    pending.sync();
    return pending.status() == QSettings::NoError && QFileInfo(file).isFile() &&
           pending.value(name).toByteArray() == proof;
}

void cleanup_update(const QString &root, const QString &file, const QString &name, const QByteArray &proof) {
    // Older receipts carry only the combined identity, followed by the same SHA-256 digest.
    if ((proof.size() != 64 && proof.size() != 96) || !update_folder_name(name))
        return;
    const auto path = QDir(root).filePath(name + '/' + setup_name);
    if (!desktop_platform::remove_update_installer(path, proof.chopped(32), proof.last(32)) ||
        !safe_receipt_file(file) || !QFileInfo::exists(file))
        return;
    QSettings pending(file, QSettings::IniFormat);
    pending.sync();
    if (pending.status() == QSettings::NoError && pending.value(name).toByteArray() == proof) {
        pending.remove(name);
        pending.sync();
    }
}

void retry_update_cleanup(const QString &root, const QString &file) {
    // Only the generated directory name is persisted. Never accept an absolute or relative path from the cache.
    if (!safe_receipt_file(file))
        return;
    QSettings pending(file, QSettings::IniFormat);
    pending.sync();
    if (pending.status() == QSettings::NoError)
        for (const auto &name : pending.childKeys())
            cleanup_update(root, file, name, pending.value(name).toByteArray());
}
#endif

struct release_version {
    QStringList numbers;
    QStringList prerelease;
};

std::optional<release_version> parse_version(const QString &tag) {
    static const QRegularExpression pattern(
        R"(^v?(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(?:-([0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*))?(?:\+[0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*)?$)");
    const auto match = pattern.match(tag);
    if (!match.hasMatch() || match.capturedLength() != tag.size())
        return std::nullopt;
    release_version result{{match.captured(1), match.captured(2), match.captured(3)}, {}};
    if (!match.captured(4).isEmpty()) {
        result.prerelease = match.captured(4).split('.');
        for (const auto &part : result.prerelease) {
            const bool numeric = std::all_of(part.begin(), part.end(), [](const QChar c) { return c.isDigit(); });
            if (numeric && part.size() > 1 && part.startsWith('0'))
                return std::nullopt;
        }
    }
    return result;
}

int compare_number(const QString &left, const QString &right) {
    // String comparison avoids overflow on large version numbers from external JSON.
    if (left.size() != right.size())
        return left.size() < right.size() ? -1 : 1;
    return QString::compare(left, right, Qt::CaseSensitive);
}

int compare_versions(const release_version &left, const release_version &right) {
    for (qsizetype index = 0; index < 3; ++index) {
        const auto order = compare_number(left.numbers[index], right.numbers[index]);
        if (order != 0)
            return order;
    }
    if (left.prerelease.isEmpty() || right.prerelease.isEmpty())
        return left.prerelease.isEmpty() == right.prerelease.isEmpty() ? 0 : left.prerelease.isEmpty() ? 1 : -1;
    for (qsizetype index = 0; index < qMin(left.prerelease.size(), right.prerelease.size()); ++index) {
        const auto &a = left.prerelease[index];
        const auto &b = right.prerelease[index];
        const bool a_numeric = std::all_of(a.begin(), a.end(), [](const QChar c) { return c.isDigit(); });
        const bool b_numeric = std::all_of(b.begin(), b.end(), [](const QChar c) { return c.isDigit(); });
        const auto order = a_numeric && b_numeric   ? compare_number(a, b)
                           : a_numeric != b_numeric ? (a_numeric ? -1 : 1)
                                                    : QString::compare(a, b, Qt::CaseSensitive);
        if (order != 0)
            return order;
    }
    return left.prerelease.size() == right.prerelease.size()  ? 0
           : left.prerelease.size() < right.prerelease.size() ? -1
                                                              : 1;
}

bool secure_url(const QUrl &url) {
    return url.isValid() && url.scheme() == "https" && url.userInfo().isEmpty() &&
           (url.port() == -1 || url.port() == 443) && !url.hasFragment();
}

bool release_link(const QUrl &url, const QString &tag) {
    return secure_url(url) && url.host() == "github.com" && !url.hasQuery() &&
           url.path() == QString(repository_path) + "tag/" + tag;
}

void keep_newer_release(QJsonObject &latest, const QJsonObject &candidate) {
    if (candidate.isEmpty())
        return;
    const auto tag = candidate.value("tag_name").toString();
    if (latest.isEmpty() || *UpdateChecker::compare_release_versions(tag, latest.value("tag_name").toString()) > 0)
        latest = candidate;
}

// Public release links carry no verified installer metadata. Only offer the release page.
QJsonObject public_release(const QUrl &url) {
    const auto tag = url.fileName();
    if (!release_link(url, tag) || !parse_version(tag))
        return {};
    return {{"tag_name", tag}, {"html_url", url.toString()}};
}

QJsonObject preview_release(const QByteArray &feed) {
    QXmlStreamReader xml(feed);
    QJsonObject latest;
    constexpr auto atom = u"http://www.w3.org/2005/Atom";
    if (!xml.readNextStartElement() || xml.name() != u"feed" || xml.namespaceUri() != atom)
        return {};
    while (xml.readNextStartElement()) {
        if (xml.name() != u"entry" || xml.namespaceUri() != atom) {
            xml.skipCurrentElement();
            continue;
        }
        while (xml.readNextStartElement()) {
            if (xml.name() == u"link" && xml.namespaceUri() == atom && xml.attributes().value("rel") == u"alternate")
                keep_newer_release(latest,
                                   public_release(QUrl(xml.attributes().value("href").toString(), QUrl::StrictMode)));
            xml.skipCurrentElement();
        }
    }
    while (!xml.atEnd())
        xml.readNext();
    return xml.hasError() ? QJsonObject{} : latest;
}

bool asset_link(const QUrl &url, const QString &tag, const QString &name) {
    return secure_url(url) && url.host() == "github.com" && !url.hasQuery() &&
           url.path() == QString(repository_path) + "download/" + tag + '/' + name;
}

bool download_redirect(const QUrl &url, const QUrl &original) {
    return secure_url(url) && (url == original || url.host() == "release-assets.githubusercontent.com" ||
                               url.host() == "objects.githubusercontent.com");
}

QNetworkRequest request(const QUrl &url) {
    QNetworkRequest result(url);
    result.setRawHeader("User-Agent", "Fora.Deck/" + QCoreApplication::applicationVersion().toLatin1());
    result.setRawHeader("Accept-Encoding", "identity");
    result.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::UserVerifiedRedirectPolicy);
    result.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    result.setTransferTimeout(15000);
    result.setMaximumRedirectsAllowed(5);
    return result;
}
}

std::optional<int> UpdateChecker::compare_release_versions(const QString &left, const QString &right) {
    const auto a = parse_version(left);
    const auto b = parse_version(right);
    if (!a || !b)
        return std::nullopt;
    return compare_versions(*a, *b);
}

UpdateChecker::release_selection UpdateChecker::select_release_page(const QByteArray &json,
                                                                    const QString &current_version,
                                                                    const QString &channel,
                                                                    const QJsonObject &previous) {
    release_selection result;
    if (!parse_version(current_version)) {
        result.error = "invalid_current_version";
        return result;
    }
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(json, &error);
    if (error.error != QJsonParseError::NoError || !document.isArray()) {
        result.error = "invalid_release_json";
        return result;
    }
    auto releases = document.array();
    result.page_size = releases.size();
    if (!previous.isEmpty())
        releases.prepend(previous);
    for (const auto &value : releases) {
        if (!value.isObject()) {
            result.error = "invalid_release_record";
            break;
        }
        const auto release = value.toObject();
        const auto draft = release.value("draft");
        if (draft.isBool() && draft.toBool())
            continue;
        if (!draft.isBool() || !release.value("prerelease").isBool() || !release.value("tag_name").isString() ||
            !release.value("published_at").isString()) {
            result.error = "invalid_release_fields";
            break;
        }
        if (release.value("published_at").toString().isEmpty() ||
            (channel != "preview" && release.value("prerelease").toBool()))
            continue;
        const auto tag = release.value("tag_name").toString();
        const auto version = parse_version(tag);
        if (!version)
            continue;
        if (!release_link(QUrl(release.value("html_url").toString()), tag)) {
            result.error = "invalid_release_link";
            break;
        }
        keep_newer_release(result.release, release);
    }
    if (!result.error.isEmpty()) {
        result.release = {};
        return result;
    }
    if (!result.release.isEmpty())
        result.update_available =
            *compare_release_versions(result.release.value("tag_name").toString(), current_version) > 0;
    return result;
}

void UpdateChecker::clear_available_release() {
    latest_release = {};
    release_tag.clear();
    release_url.clear();
    installer_url.clear();
    installer_digest.clear();
    installer_size = 0;
}

void UpdateChecker::set_channel(const QString &channel) {
    const QString normalized = channel == "preview" ? "preview" : "stable";
    if (channel_changing || normalized == update_channel)
        return;
    {
        // Cancellation emits synchronous callbacks; none may start a request under the previous channel.
        QScopedValueRollback<bool> switching(channel_changing, true);
        clear_available_release();
        cancel();
        update_channel = normalized;
    }
    emit channel_changed();
}

UpdateChecker::UpdateChecker(QObject *const parent, QNetworkAccessManager *manager)
    : UpdateChecker(parent, manager, {}) {
}

UpdateChecker::UpdateChecker(QObject *const parent, QNetworkAccessManager *manager, const QString &root)
    : QObject(parent), network(manager ? manager : new QNetworkAccessManager(this)),
      download_root(root.isEmpty() ? QDir::tempPath() : root) {
#ifdef Q_OS_WIN
    if (!application_paths::startup_check()) {
        const auto cache = root.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::CacheLocation) : root;
        if (QDir::isAbsolutePath(cache) && QDir::isAbsolutePath(download_root)) {
            cleanup_file = QDir(cache).filePath("update-cleanup.ini");
            if (QFileInfo::exists(cleanup_file) && desktop_platform::installed_for_updates())
                cleanup_job = QtConcurrent::run(retry_update_cleanup, download_root, cleanup_file);
        }
    }
#endif
    qRegisterMetaType<operation_result>();
    deadline.setSingleShot(true);
    connect(&deadline, &QTimer::timeout, this, [this] {
        fail(QCoreApplication::translate("Fora.Deck", "The update request timed out. Please try again."),
             "request_timeout");
    });
}

UpdateChecker::~UpdateChecker() {
    stop_request();
}

void UpdateChecker::stop_request() {
    deadline.stop();
    if (reply) {
        auto *pending = reply;
        reply = nullptr;
        pending->disconnect(this);
        pending->abort();
        pending->deleteLater();
    }
    installer.close();
    response.clear();
    authorization_token.clear();
#ifdef Q_OS_WIN
    if (download_directory && installer_identity.size() == 64 && !application_paths::startup_check()) {
        // A cancelled or rejected handoff has no wizard to own the file. Only touch the verified object.
        cleanup_job =
            QtConcurrent::run(cleanup_update, download_root, cleanup_file, QDir(download_directory->path()).dirName(),
                              installer_identity + download_hash.result());
    }
    installer_identity.clear();
#endif
    download_directory.reset();
}

quint64 UpdateChecker::begin_request(const request_kind kind) {
    stop_request();
    current_request = kind;
    const auto id = ++request_sequence;
    request_id = id;
    cacheable_check = false;
    state = operation_state::loading;
    emit operation_changed({request_id, kind == request_kind::check ? "updates_check" : "updates_download", state, {}});
    emit busy_changed();
    return id;
}

void UpdateChecker::finish_request(const operation_state result, const operation_error &error) {
    state = result;
    emit operation_changed(
        {request_id, current_request == request_kind::check ? "updates_check" : "updates_download", state, error});
    emit busy_changed();
}

void UpdateChecker::fail(const QString &message, const QString &technical_reason, const operation_error_source source) {
    if (!is_busy())
        return;
    const operation_error error{message, technical_reason, source};
    if (current_request == request_kind::check && cacheable_check)
        cache_result(operation_state::error, error);
    stop_request();
    finish_request(operation_state::error, error);
    emit failed(error.user_message);
}

void UpdateChecker::cancel() {
    if (!is_busy()) {
        stop_request();
        return;
    }
    const bool checking = current_request == request_kind::check;
    if (checking && cacheable_check)
        cache_result(operation_state::cancelled);
    stop_request();
    finish_request(operation_state::cancelled);
    if (checking)
        emit check_cancelled();
}

void UpdateChecker::cache_result(const operation_state state, const operation_error &error) {
    cached_check result;
    result.age.start();
    result.authenticated = check_authenticated;
    result.release = state == operation_state::completed ? latest_release : QJsonObject{};
    result.state = state;
    result.error = error;
    check_cache.insert(check_key, result);
}

quint64 UpdateChecker::check(const QString &token) {
    if (channel_changing || is_busy())
        return 0;
    clear_available_release();
    const auto id = begin_request(request_kind::check);
    if (request_id != id || !is_busy())
        return id;
    emit check_started();
    if (request_id != id || !is_busy())
        return id;
    const auto trimmed_token = token.trimmed();
    if (trimmed_token.size() > 1024 || !std::all_of(trimmed_token.begin(), trimmed_token.end(), [](const QChar c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
        })) {
        fail(QCoreApplication::translate("Fora.Deck", "The GitHub token contains invalid characters."),
             "invalid_token_characters", operation_error_source::validation);
        return id;
    }
    if (!parse_version(QCoreApplication::applicationVersion())) {
        fail(QCoreApplication::translate("Fora.Deck", "The current application version is invalid."),
             "invalid_current_version", operation_error_source::validation);
        return id;
    }
    release_page = 0;
    check_authenticated = !trimmed_token.isEmpty();
    check_key = update_channel.toLatin1() + ':' +
                (check_authenticated ? QCryptographicHash::hash(trimmed_token.toUtf8(), QCryptographicHash::Sha256)
                                     : QByteArray{});
    // Reading the cache does not extend its lifetime; remove expired entries along with token fingerprints.
    for (auto it = check_cache.begin(); it != check_cache.end();) {
        const auto interval = it->authenticated ? authenticated_check_interval : anonymous_check_interval;
        if (it->age.elapsed() >= interval)
            it = check_cache.erase(it);
        else
            ++it;
    }
    const auto cached = check_cache.constFind(check_key);
    if (cached != check_cache.cend()) {
        if (cached->state == operation_state::error) {
            fail(cached->error.user_message, cached->error.technical_reason, cached->error.source);
        } else if (cached->state == operation_state::cancelled) {
            finish_request(operation_state::cancelled);
            emit check_cancelled();
        } else {
            latest_release = cached->release;
            select_release();
        }
        return id;
    }
    cacheable_check = true;
    authorization_token = trimmed_token.toLatin1();
    deadline.start(60000);
    request_releases();
    return id;
}

void UpdateChecker::request_releases(const bool public_fallback) {
    response.clear();
    using_public_fallback = public_fallback;
    if (public_fallback) {
        authorization_token.clear();
        // Read GitHub's public release links without spending a REST API request or forwarding credentials.
        const bool preview = update_channel == "preview";
        auto query = request(QUrl(preview ? "https://github.com/ForaSource/Fora.Deck/releases.atom"
                                          : "https://github.com/ForaSource/Fora.Deck/releases/latest"));
        query.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        reply = preview ? network->get(query) : network->head(query);
    } else {
        auto query =
            request(QUrl(QString("https://api.github.com/repos/ForaSource/Fora.Deck/releases?per_page=100&page=%1")
                             .arg(++release_page)));
        query.setRawHeader("Accept", "application/vnd.github+json");
        query.setRawHeader("X-GitHub-Api-Version", "2022-11-28");
        if (!authorization_token.isEmpty())
            query.setRawHeader("Authorization", "Bearer " + authorization_token);
        reply = network->get(query);
    }
    reply->setReadBufferSize(256 * 1024);
    connect(reply, &QNetworkReply::redirected, this, [this](const QUrl &) {
        fail(QCoreApplication::translate("Fora.Deck", "GitHub returned an unexpected redirect."),
             "unexpected_redirect");
    });
    connect(reply, &QIODevice::readyRead, this, &UpdateChecker::read_response);
    connect(reply, &QNetworkReply::finished, this, &UpdateChecker::finish_reply);
}

void UpdateChecker::read_response() {
    if (!reply || !reply->isOpen())
        return;
    // An intermediate redirect body is not part of the installer.
    if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200) {
        reply->readAll();
        return;
    }
    while (reply && reply->bytesAvailable() > 0) {
        const auto bytes = reply->read(64 * 1024);
        if (bytes.isEmpty())
            break;
        if (current_request == request_kind::download) {
            if (installer.pos() > installer_size - bytes.size()) {
                fail(QCoreApplication::translate("Fora.Deck", "The installer size does not match the GitHub release."),
                     "installer_size_mismatch");
                return;
            }
            if (installer.write(bytes) != bytes.size()) {
                fail(QCoreApplication::translate(
                         "Fora.Deck",
                         "Could not write the downloaded installer. Check free disk space and permissions."),
                     installer.errorString(), operation_error_source::filesystem);
                return;
            }
            download_hash.addData(bytes);
            emit download_progress(installer.pos(), installer_size);
        } else {
            if (response.size() > metadata_limit - bytes.size()) {
                fail(QCoreApplication::translate("Fora.Deck", "The GitHub response is too large."),
                     "metadata_limit_exceeded");
                return;
            }
            response.append(bytes);
        }
    }
}

void UpdateChecker::finish_reply() {
    read_response();
    if (!reply)
        return;
    auto *finished = reply;
    reply = nullptr;
    finished->deleteLater();
    const auto status = finished->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const auto network_reason =
        QString("network_error=%1; http_status=%2").arg(static_cast<int>(finished->error())).arg(status);
    if (current_request == request_kind::check && using_public_fallback) {
        QJsonObject release;
        if (finished->error() == QNetworkReply::NoError) {
            if (update_channel == "preview" && status == 200)
                release = preview_release(response);
            else if (update_channel == "stable" &&
                     (status == 301 || status == 302 || status == 303 || status == 307 || status == 308))
                release = public_release(
                    finished->url().resolved(finished->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl()));
        }
        response.clear();
        if (release.isEmpty()) {
            fail(
                QCoreApplication::translate("Fora.Deck", "GitHub has limited update requests. Please try again later."),
                "public_release_unavailable: " + network_reason);
            return;
        }
        keep_newer_release(latest_release, release);
        deadline.stop();
        cache_result();
        select_release();
        return;
    }
    if (current_request == request_kind::check && status == 401) {
        fail(QCoreApplication::translate(
                 "Fora.Deck", "GitHub rejected the personal token. Replace or delete it in the update settings."),
             network_reason);
        return;
    }
    if (status == 403 || status == 429) {
        if (current_request == request_kind::check) {
            request_releases(true);
            return;
        }
        fail(QCoreApplication::translate("Fora.Deck", "GitHub has limited update requests. Please try again later."),
             network_reason);
        return;
    }
    if (finished->error() != QNetworkReply::NoError || status != 200) {
        fail(QCoreApplication::translate(
                 "Fora.Deck",
                 "Could not retrieve the update from GitHub. Check your internet connection and try again."),
             network_reason);
        return;
    }
    if (current_request == request_kind::download) {
        if (installer.pos() != installer_size || download_hash.result() != installer_digest) {
            fail(QCoreApplication::translate("Fora.Deck",
                                             "Installer verification failed. The file was removed; please try again."),
                 installer.pos() != installer_size ? "installer_size_mismatch" : "installer_digest_mismatch");
            return;
        }
        if (!installer.flush()) {
            fail(QCoreApplication::translate(
                     "Fora.Deck", "Could not write the downloaded installer. Check free disk space and permissions."),
                 installer.errorString(), operation_error_source::filesystem);
            return;
        }
#ifdef Q_OS_WIN
        // Bind the receipt to the file still open from NewOnly, before handing its path to the installer.
        installer_identity = desktop_platform::update_installer_identity(installer);
        download_directory->setAutoRemove(false);
#endif
        installer.close();
        deadline.stop();
        finish_request(operation_state::completed);
        emit installer_ready();
        return;
    }
    const auto selection =
        select_release_page(response, QCoreApplication::applicationVersion(), update_channel, latest_release);
    response.clear();
    if (!selection.error.isEmpty()) {
        fail(selection.error == "invalid_release_link"
                 ? QCoreApplication::translate("Fora.Deck", "GitHub returned an invalid release link.")
                 : QCoreApplication::translate("Fora.Deck", "GitHub returned an invalid release list."),
             selection.error);
        return;
    }
    latest_release = selection.release;
    if (selection.page_size == 100) {
        if (release_page >= 20) {
            fail(QCoreApplication::translate("Fora.Deck",
                                             "The release list is too long. Open GitHub to check for updates."),
                 "release_page_limit_exceeded");
            return;
        }
        request_releases();
        return;
    }
    deadline.stop();
    cache_result();
    authorization_token.clear();
    select_release();
}

void UpdateChecker::select_release() {
    const auto current = parse_version(QCoreApplication::applicationVersion());
    if (!current) {
        fail(QCoreApplication::translate("Fora.Deck", "The current application version is invalid."),
             "invalid_current_version", operation_error_source::validation);
        return;
    }
    const auto latest = parse_version(latest_release.value("tag_name").toString());
    if (!latest || compare_versions(*latest, *current) <= 0) {
        finish_request(operation_state::completed);
        emit up_to_date(latest.has_value());
        return;
    }
    release_tag = latest_release.value("tag_name").toString();
    release_url = QUrl(latest_release.value("html_url").toString());
#if defined(Q_OS_WIN) && defined(__MINGW32__)
    const QString compiler = "mingw";
#elif defined(Q_OS_WIN) && defined(_MSC_VER)
    const QString compiler = "msvc";
#else
    const QString compiler;
#endif
    auto full_version = release_tag;
    if (full_version.startsWith('v'))
        full_version.remove(0, 1);
    const auto installer_name = "Fora.Deck-" + full_version + "-windows-x64-" + compiler + "-setup.exe";
    for (const auto &value : latest_release.value("assets").toArray()) {
        const auto asset = value.toObject();
        const auto name = asset.value("name").toString();
        if (compiler.isEmpty() || QSysInfo::buildCpuArchitecture() != "x86_64" || name != installer_name)
            continue;
        const auto url = QUrl(asset.value("browser_download_url").toString());
        const auto digest = asset.value("digest").toString();
        static const QRegularExpression digest_pattern("^sha256:[0-9a-fA-F]{64}$");
        const auto size = asset.value("size").toInteger(-1);
        if (asset.value("state").toString() != "uploaded" || !asset_link(url, release_tag, name) ||
            !digest_pattern.match(digest).hasMatch() || digest.size() != 71 || size <= 0 || size > installer_limit)
            continue;
        // Do not arbitrarily choose among multiple installers serving the same purpose.
        if (!installer_url.isEmpty()) {
            installer_url.clear();
            break;
        }
        installer_url = url;
        installer_digest = QByteArray::fromHex(digest.mid(7).toLatin1());
        installer_size = size;
    }
    finish_request(operation_state::completed);
    emit update_available();
}

bool UpdateChecker::can_install() const {
    return !installer_url.isEmpty() && desktop_platform::installed_for_updates();
}

quint64 UpdateChecker::download() {
    if (channel_changing || is_busy())
        return 0;
    const auto id = begin_request(request_kind::download);
    if (request_id != id || !is_busy())
        return id;
    if (!can_install()) {
        fail(QCoreApplication::translate(
                 "Fora.Deck",
                 "This installation can no longer be updated automatically. Please open the release on GitHub."),
             "automatic_updates_unavailable", operation_error_source::platform);
        return id;
    }
    download_directory = std::make_unique<QTemporaryDir>(QDir(download_root).filePath("foradeck-update-XXXXXX"));
    if (!download_directory->isValid()) {
        fail(QCoreApplication::translate("Fora.Deck", "Could not create a temporary folder for the update."),
             download_directory->errorString(), operation_error_source::filesystem);
        return id;
    }
    installer.setFileName(download_directory->filePath(setup_name));
    // On Windows the same handle must also provide the new file's identity.
    if (!installer.open(QIODevice::ReadWrite | QIODevice::NewOnly)) {
        fail(QCoreApplication::translate(
                 "Fora.Deck", "Could not write the downloaded installer. Check free disk space and permissions."),
             installer.errorString(), operation_error_source::filesystem);
        return id;
    }
    download_hash.reset();
    deadline.start(15 * 60 * 1000);
    emit download_progress(0, installer_size);
    if (request_id != id || !is_busy())
        return id;
    reply = network->get(request(installer_url));
    reply->setReadBufferSize(256 * 1024);
    connect(reply, &QNetworkReply::redirected, this, [this](const QUrl &url) {
        if (download_redirect(url, installer_url))
            reply->redirectAllowed();
        else
            fail(QCoreApplication::translate("Fora.Deck", "GitHub returned an unexpected redirect."),
                 "unexpected_redirect");
    });
    connect(reply, &QIODevice::readyRead, this, &UpdateChecker::read_response);
    connect(reply, &QNetworkReply::finished, this, &UpdateChecker::finish_reply);
    return id;
}

bool UpdateChecker::launch_installer(QString &error) {
    if (is_busy() || !download_directory || !can_install() || installer.isOpen()) {
        error = QCoreApplication::translate(
            "Fora.Deck",
            "This installation can no longer be updated automatically. Please open the release on GitHub.");
        return false;
    }
#ifdef Q_OS_WIN
    // Hold a reader across the receipt commit and handoff. A concurrent cleanup needs exclusive file access.
    QFile verified(installer.fileName());
    QCryptographicHash contents(QCryptographicHash::Sha256);
    if (installer_identity.size() != 64 || installer_digest.size() != 32 || !verified.open(QIODevice::ReadOnly) ||
        verified.size() != installer_size ||
        desktop_platform::update_installer_identity(verified) != installer_identity || !contents.addData(&verified) ||
        contents.result() != installer_digest ||
        !record_update(cleanup_file, QDir(download_directory->path()).dirName(),
                       installer_identity + installer_digest)) {
        error = QCoreApplication::translate(
            "Fora.Deck",
            "This installation can no longer be updated automatically. Please open the release on GitHub.");
        return false;
    }
#endif
    if (!desktop_platform::start_update_installer(installer.fileName(), error))
        return false;
    // The installer reads itself after Fora.Deck exits. Only a later startup can collect a successful handoff.
    download_directory->setAutoRemove(false);
    download_directory.reset();
    return true;
}
