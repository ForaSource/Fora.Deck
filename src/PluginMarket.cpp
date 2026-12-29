#include <algorithm>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTimer>

#include "PluginMarket.h"

namespace foradeck {
namespace {
constexpr qint64 mib = 1024 * 1024;
const QString repository = QStringLiteral("ForaSource/Fora.Deck.Plugins");

QString message(const char *text) {
    return QCoreApplication::translate("Fora.Deck", text);
}

// Git hashes the object header together with its bytes. Reject mixed revisions if main moves during a download.
bool matches(const QByteArray &bytes, const QByteArray &expected) {
    if (bytes.isEmpty() || expected.size() != 40)
        return false;
    QCryptographicHash git(QCryptographicHash::Sha1);
    git.addData("blob " + QByteArray::number(bytes.size()) + '\0');
    git.addData(bytes);
    return git.result().toHex() == expected;
}

QString display_text(QString text, qsizetype limit) {
    text = text.simplified();
    return valid_plugin_text(text, limit) ? text : QString{};
}

QString addons_path(const QString &profile_directory, bool create) {
    const auto root = QFileInfo(profile_directory).canonicalFilePath();
    if (root.isEmpty())
        return {};
    QDir profile(root);
    if (create && !profile.exists("addons") && !profile.mkdir("addons"))
        return {};
    const QFileInfo dir(profile.filePath("addons"));
    if (!dir.isDir() || dir.isSymLink() || dir.canonicalFilePath() != dir.absoluteFilePath())
        return {};
    return dir.absoluteFilePath();
}
}

QUrl market_plugin::github_url() const {
    return QUrl("https://github.com/" + repository + "/tree/" + revision + "/plugins/" + package.id);
}

QUrl market_plugin::raw_url(const QString &file) const {
    // Even with bundled hashes, never fetch a removed package from an old commit.
    return QUrl("https://raw.githubusercontent.com/" + repository + "/main/plugins/" + package.id + "/" + file);
}

static QVector<market_plugin> parse_index(const QByteArray &data, QString &error, bool snapshot) {
    error.clear();
    const auto root = QJsonDocument::fromJson(data).object();
    static const QRegularExpression revision(QStringLiteral("\\A[0-9a-f]{40}\\z"));
    if (!root.value("tree").isArray() || !root.value("truncated").isBool() ||
        (snapshot && !revision.match(root.value("revision").toString()).hasMatch())) {
        error = message("The plugin market index is invalid. Refresh to try again.");
        return {};
    }
    if (root.value("truncated").toBool()) {
        error = message("The plugin market index is incomplete. Refresh to try again.");
        return {};
    }
    QMap<QString, market_plugin> folders;
    const auto tree = root.value("tree").toArray();
    const QStringList names{"manifest.json", "manifest.json.in", "README.md",
                            "LICENSE",       "main.js",          plugin_entry_name(plugin_kind::native),
                            "CMakeLists.txt"};
    for (const auto &item : tree) {
        const auto blob = item.toObject();
        if (blob.value("path").toString().isEmpty() || blob.value("type").toString().isEmpty()) {
            error = message("The plugin market index is invalid. Refresh to try again.");
            return {};
        }
        const auto parts = blob.value("path").toString().split('/');
        if (parts.size() != 3 || parts[0] != "plugins" || !valid_plugin_id(parts[1]) || !names.contains(parts[2]))
            continue;
        auto &plugin = folders[parts[1]];
        const auto sha = blob.value("sha").toString();
        if (blob.value("type") != "blob" || blob.value("mode") != "100644" || !revision.match(sha).hasMatch() ||
            plugin.hashes.contains(parts[2])) {
            error = message("The plugin market index is invalid. Refresh to try again.");
            return {};
        }
        if (snapshot) {
            plugin.revision = root.value("revision").toString();
            if (parts[2] == "README.md")
                plugin.readme = blob.value("content").toString().toUtf8();
            else if (parts[2] == "manifest.json" || parts[2] == "manifest.json.in")
                plugin.manifest = blob.value("content").toString().toUtf8();
        }
        plugin.package.id = parts[1];
        plugin.hashes.insert(parts[2], sha.toLatin1());
    }
    QVector<market_plugin> results;
    for (auto &plugin : folders) {
        const auto &files = plugin.hashes;
        const bool has_entry =
            plugin.source_only() ? files.contains("CMakeLists.txt")
                                 : files.contains("main.js") || files.contains(plugin_entry_name(plugin_kind::native));
        if (!files.contains("README.md") || !files.contains("LICENSE") ||
            files.contains("manifest.json") == plugin.source_only() || !has_entry ||
            (snapshot && (plugin.manifest.size() > 64 * 1024 || plugin.readme.size() > mib ||
                          !plugin.read_metadata(plugin.manifest, plugin.readme)))) {
            error = message("Some plugins could not be verified. Refresh to try again.");
            return {};
        }
        results.append(plugin);
    }
    return results;
}

QVector<market_plugin> market_index(const QByteArray &data, QString &error) {
    if (!data.isNull())
        return parse_index(data, error, false);
    QFile snapshot(":/assets/plugin_market.json");
    if (!snapshot.open(QIODevice::ReadOnly)) {
        error = message("Could not load the plugin market. Check your connection and refresh.");
        return {};
    }
    return parse_index(snapshot.readAll(), error, true);
}

bool market_plugin::read_metadata(const QByteArray &json, const QByteArray &documentation) {
    const auto parsed = parse_plugin_manifest(json, source_only());
    if (!parsed.error.isEmpty() || parsed.id != package.id ||
        !matches(json, hashes.value(source_only() ? "manifest.json.in" : "manifest.json")) ||
        !matches(documentation, hashes.value("README.md")) ||
        (source_only() ? parsed.kind != plugin_kind::native || !hashes.contains("CMakeLists.txt")
                       : !hashes.contains(plugin_entry_name(parsed.kind))))
        return false;
    package = parsed;
    manifest = json;
    readme = documentation;
    const auto object = QJsonDocument::fromJson(json).object();
    author = display_text(object.value("author").toString(), 100);
    description = display_text(object.value("description").toString(), 360);
    description_ru = display_text(object.value("description_ru").toString(), 360);
    // The registry's original packages put the author in the README information table.
    const auto lines = QString::fromUtf8(readme).split('\n');
    static const QRegularExpression author_row(R"(^\|\s*Author\s*\|\s*([^|]+)\|\s*$)",
                                               QRegularExpression::CaseInsensitiveOption);
    for (const auto &raw : lines) {
        const auto line = raw.trimmed();
        if (line.isEmpty() || line.startsWith('#'))
            continue;
        if (author.isEmpty() && line.startsWith('|'))
            author = display_text(author_row.match(line).captured(1), 100);
        if (description.isEmpty() && !line.startsWith('|') && !line.startsWith('!'))
            description = display_text(line, 360);
        if (!author.isEmpty() && !description.isEmpty())
            break;
    }
    return true;
}

plugin_package install_market_plugin(const market_plugin &plugin, const QByteArray &entry, const QByteArray &license,
                                     const QString &profile_directory, const QStringList &external_manifests) {
    const auto &id = plugin.package.id;
    const auto file = plugin_entry_name(plugin.package.kind);
    plugin_package result;
    result.error = message("Plugin verification failed. Refresh the market and try again.");
    if (plugin.read_only || !valid_plugin_id(id) || plugin.source_only() ||
        !matches(plugin.manifest, plugin.hashes.value("manifest.json")) ||
        !matches(plugin.readme, plugin.hashes.value("README.md")) || !matches(entry, plugin.hashes.value(file)) ||
        !matches(license, plugin.hashes.value("LICENSE")))
        return result;
    const auto existing = scan_plugin_packages(profile_directory, external_manifests);
    if (std::ranges::find(existing, id, &plugin_package::id) != existing.end()) {
        result.error = message("Duplicate plugin identifier.");
        return result;
    }
    result.error = message("Could not install this plugin. Check the profile folder and available space.");
    const auto addons = addons_path(profile_directory, true);
    if (addons.isEmpty())
        return result;
    const auto target = QDir(addons).filePath(id);
    if (QFileInfo::exists(target) || QFileInfo(target).isSymLink())
        return result;
    // Keep incomplete packages outside the discovery directory, on the same filesystem.
    QTemporaryDir stage(QFileInfo(addons).dir().filePath(".plugin-XXXXXX"));
    if (!stage.isValid())
        return result;
    const auto write = [&](const QString &name, const QByteArray &bytes) {
        QFile output(stage.filePath(name));
        return output.open(QIODevice::WriteOnly | QIODevice::NewOnly) && output.write(bytes) == bytes.size() &&
               output.flush();
    };
    if (!write("manifest.json", plugin.manifest) || !write(file, entry) || !write("README.md", plugin.readme) ||
        !write("LICENSE", license))
        return result;
    auto verified = read_plugin_package(stage.filePath("manifest.json"));
    if (!verified.error.isEmpty())
        return verified;
    if (verified.id != id || verified.kind != plugin.package.kind || !QDir().rename(stage.path(), target))
        return result;
    stage.setAutoRemove(false);
    verified.manifest_path = QDir(target).filePath("manifest.json");
    return verified;
}

bool remove_market_plugin(const plugin_package &package, const QString &profile_directory) {
    const auto addons = addons_path(profile_directory, false);
    if (addons.isEmpty() || !valid_plugin_id(package.id) || !package.error.isEmpty() || package.digest.isEmpty())
        return false;
    const QDir folder(QDir(addons).filePath(package.id));
    if (package.manifest_path != folder.filePath("manifest.json") ||
        read_plugin_package(package.manifest_path).digest != package.digest)
        return false;
    const QStringList names{"manifest.json", plugin_entry_name(package.kind), "README.md", "LICENSE"};
    const auto contents = folder.entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
    for (const auto &file : contents)
        if (!file.isFile() || file.isSymLink() || !names.contains(file.fileName()))
            return false;
    QTemporaryDir stage(QFileInfo(addons).dir().filePath(".plugin-XXXXXX"));
    return stage.isValid() && QDir().rename(folder.path(), stage.filePath("package"));
}

PluginMarket::PluginMarket(QObject *parent, QNetworkAccessManager *manager)
    : QObject(parent), network(manager ? manager : new QNetworkAccessManager(this)), refresh_timeout(new QTimer(this)) {
    refresh_timeout->setSingleShot(true);
}

void PluginMarket::get(const QUrl &url, qint64 limit, std::function<void(QByteArray)> complete) {
    // An aborted manifest request must not start a new README request after the deadline.
    if (loading && !refresh_timeout->isActive()) {
        complete({});
        return;
    }
    QNetworkRequest request(url);
    request.setRawHeader("User-Agent", "Fora.Deck");
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setTransferTimeout(15000);
    auto *reply = network->get(request);
    reply->setReadBufferSize(limit + 1);
    if (loading)
        connect(refresh_timeout, &QTimer::timeout, reply, [reply] {
            if (!reply->isFinished())
                reply->abort();
        });
    connect(reply, &QNetworkReply::readyRead, reply, [reply, limit] {
        if (reply->bytesAvailable() > limit)
            reply->abort();
    });
    connect(reply, &QNetworkReply::finished, this, [reply, limit, complete = std::move(complete)] {
        reply->deleteLater();
        const bool ok = reply->error() == QNetworkReply::NoError &&
                        reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 200 &&
                        reply->bytesAvailable() <= limit;
        const auto data = ok ? reply->readAll() : QByteArray{};
        complete(ok && data.isNull() ? QByteArray("") : data);
    });
}

void PluginMarket::refresh() {
    if (busy())
        return;
    loading = true;
    load_error.clear();
    incoming.clear();
    // Reserve the last 15 seconds of the refresh for the website.
    refresh_timeout->start(45000);
    emit changed();
    get(QUrl("https://api.github.com/repos/" + repository + "/git/trees/main?recursive=1"), 8 * mib,
        [this](const QByteArray &tree) {
            if (tree.isNull()) {
                load_fallback(true);
                return;
            }
            pending = market_index(tree, load_error);
            load_next();
        });
}

void PluginMarket::load_next() {
    if (!refresh_timeout->isActive()) {
        pending.clear();
        if (in_flight != 0)
            return;
        load_fallback(false);
        return;
    }
    while (in_flight < 4 && !pending.isEmpty()) {
        auto plugin = pending.takeFirst();
        ++in_flight;
        get(plugin.raw_url(plugin.source_only() ? "manifest.json.in" : "manifest.json"), 64 * 1024,
            [this, plugin](const QByteArray &json) {
                get(plugin.raw_url("README.md"), mib, [this, plugin, json](const QByteArray &readme) mutable {
                    if (plugin.read_metadata(json, readme))
                        incoming.append(plugin);
                    else if (load_error.isEmpty())
                        load_error = message("Some plugins could not be verified. Refresh to try again.");
                    --in_flight;
                    load_next();
                });
            });
    }
    if (in_flight != 0)
        return;
    if (!load_error.isEmpty()) {
        load_fallback(false);
        return;
    }
    has_index = true;
    std::ranges::sort(incoming, {}, [](const market_plugin &plugin) { return plugin.package.id; });
    available = std::move(incoming);
    finish_refresh();
}

void PluginMarket::load_fallback(bool api_unavailable) {
    incoming.clear();
    if (!refresh_timeout->isActive()) {
        load_error = message("The plugin market refresh timed out. Refresh to try again.");
        api_unavailable = false;
    }
    refresh_timeout->start(15000);
    get(QUrl("https://forasource.github.io/plugins/catalog.json"), 8 * mib,
        [this, api_unavailable](const QByteArray &data) {
            QString error;
            auto website = parse_index(data, error, true);
            const bool timed_out = !refresh_timeout->isActive();
            if (timed_out)
                load_error = message("The plugin market refresh timed out. Refresh to try again.");
            if (!timed_out && error.isEmpty() && !website.isEmpty()) {
                available = std::move(website);
                has_index = true;
                load_error =
                    message("Using the ForaSource website catalog. Only matching files from GitHub can be installed.");
            } else if (!has_index) {
                available = market_index({}, load_error);
                if (load_error.isEmpty())
                    load_error =
                        message("Using the bundled catalog. Only matching files from GitHub can be installed.");
            } else if (api_unavailable && !timed_out && !available.isEmpty() && !available.first().read_only) {
                load_error = message("Using the previous catalog. Only matching files from GitHub can be installed.");
            } else {
                if (load_error.isEmpty())
                    load_error = message("Could not load the plugin market. Check your connection and refresh.");
                if (!available.isEmpty()) {
                    for (auto &plugin : available)
                        plugin.read_only = true;
                    load_error += " " + message("The previous list may be out of date and is read-only.");
                }
            }
            finish_refresh();
        });
}

void PluginMarket::finish_refresh() {
    refresh_timeout->stop();
    loading = false;
    emit changed();
}

void PluginMarket::download(const QString &id) {
    if (busy())
        return;
    const auto it = std::ranges::find_if(available, [&](const auto &item) { return item.package.id == id; });
    if (it == available.end() || it->source_only() || it->read_only)
        return;
    const auto plugin = *it;
    downloading = id;
    emit changed();
    if (plugin.revision == "main") {
        download_files(plugin);
        return;
    }
    // A snapshot can be browsed offline. Recheck its metadata against main before installing.
    get(plugin.raw_url("manifest.json"), 64 * 1024, [this, plugin](const QByteArray &manifest) {
        get(plugin.raw_url("README.md"), mib, [this, plugin, manifest](const QByteArray &readme) {
            if (manifest == plugin.manifest && readme == plugin.readme) {
                download_files(plugin);
                return;
            }
            emit downloaded(plugin, {}, {});
            downloading.clear();
            emit changed();
        });
    });
}

void PluginMarket::download_files(const market_plugin &plugin) {
    get(plugin.raw_url(plugin_entry_name(plugin.package.kind)),
        plugin.package.kind == plugin_kind::javascript ? mib : 32 * mib, [this, plugin](const QByteArray &entry) {
            get(plugin.raw_url("LICENSE"), mib, [this, plugin, entry](const QByteArray &license) {
                emit downloaded(plugin, entry, license);
                downloading.clear();
                emit changed();
            });
        });
}
}
