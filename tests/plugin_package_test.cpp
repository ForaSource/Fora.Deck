#include <QBuffer>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QRandomGenerator>
#include <QTemporaryDir>
#include <QtTest>

#include "PluginMarket.h"
#include "PluginPackage.h"

namespace {
// Drive the normal request callbacks deterministically without contacting GitHub.
class MarketReply final : public QNetworkReply {
public:
    MarketReply(const QNetworkRequest &request, QObject *parent) : QNetworkReply(parent) {
        setRequest(request);
        setUrl(request.url());
        open(ReadOnly);
    }
    void finish(const QByteArray &data) {
        response.setData(data);
        response.open(ReadOnly);
        setAttribute(QNetworkRequest::HttpStatusCodeAttribute, data.isNull() ? 503 : 200);
        setFinished(true);
        emit finished();
    }
    void abort() override { finish({}); }
    qint64 bytesAvailable() const override { return response.bytesAvailable() + QNetworkReply::bytesAvailable(); }

private:
    qint64 readData(char *data, qint64 length) override { return response.read(data, length); }
    QBuffer response;
};

class MarketNetwork final : public QNetworkAccessManager {
public:
    QList<MarketReply *> requests;
    void respond(const QByteArray &bytes) {
        QVERIFY(!requests.isEmpty());
        requests.takeFirst()->finish(bytes);
    }

private:
    QNetworkReply *createRequest(Operation, const QNetworkRequest &request, QIODevice *) override {
        auto *reply = new MarketReply(request, this);
        requests.append(reply);
        return reply;
    }
};

bool write_file(const QString &path, const QByteArray &bytes) {
    QFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
}
}

class PluginPackageTest : public QObject {
    Q_OBJECT
    static QByteArray blob_id(const QByteArray &data) {
        return QCryptographicHash::hash("blob " + QByteArray::number(data.size()) + '\0' + data,
                                        QCryptographicHash::Sha1)
            .toHex();
    }
private slots:
    void unavailable_market_index_uses_bundled_hashes() {
        QString error;
        const auto plugins = foradeck::market_index({}, error);
        QVERIFY(!plugins.isEmpty());
        QVERIFY(error.isEmpty());
        QFile snapshot(":/assets/plugin_market.json");
        QVERIFY(snapshot.open(QIODevice::ReadOnly));
        const auto revision = QJsonDocument::fromJson(snapshot.readAll()).object().value("revision").toString();
        QCOMPARE(revision.size(), 40);
        for (const auto &plugin : plugins) {
            QVERIFY(!plugin.read_only);
            QVERIFY(plugin.github_url().path().contains("/tree/" + revision + "/plugins/"));
            for (const auto *name : {"manifest.json", "README.md", "main.js", "LICENSE"}) {
                QCOMPARE(plugin.hashes.value(name).size(), 40);
                QCOMPARE(plugin.raw_url(name).path(),
                         "/ForaSource/Fora.Deck.Plugins/main/plugins/" + plugin.package.id + "/" + name);
            }
        }
        QVERIFY(foradeck::market_index(R"({"truncated":false,"tree":[]})", error).isEmpty());
        QVERIFY(error.isEmpty());
    }

    void market_tries_website_before_bundled_catalog() {
        MarketNetwork network;
        foradeck::PluginMarket market(nullptr, &network);
        QFile snapshot(":/assets/plugin_market.json");
        QVERIFY(snapshot.open(QIODevice::ReadOnly));
        const auto catalog = snapshot.readAll();
        auto damaged = catalog;
        damaged.replace("Alias Inspector", "Altered");
        for (const auto &response : {QByteArray{}, QByteArray("<html>404</html>"), damaged, catalog}) {
            market.refresh();
            network.respond({});
            QCOMPARE(network.requests.size(), 1);
            QCOMPARE(network.requests.first()->url(), QUrl("https://forasource.github.io/plugins/catalog.json"));
            network.respond(response);
            QVERIFY(network.requests.isEmpty());
            QVERIFY(!market.busy());
            QVERIFY(!market.plugins().isEmpty());
            QVERIFY(market.error().contains(response == catalog ? "ForaSource" : "bundled"));
            for (const auto &plugin : market.plugins()) {
                QVERIFY(!plugin.manifest.isEmpty());
                QVERIFY(!plugin.readme.isEmpty());
            }
        }
    }

    void website_recovers_missing_metadata_and_rechecks_before_install() {
        MarketNetwork network;
        foradeck::PluginMarket market(nullptr, &network);
        QFile snapshot(":/assets/plugin_market.json");
        QVERIFY(snapshot.open(QIODevice::ReadOnly));
        const auto catalog = snapshot.readAll();
        market.refresh();
        network.respond(catalog);
        while (!network.requests.isEmpty() && network.requests.first()->url().host() == "raw.githubusercontent.com")
            network.respond({});
        QCOMPARE(network.requests.size(), 1);
        QCOMPARE(network.requests.first()->url().host(), QStringLiteral("forasource.github.io"));
        network.respond(catalog);
        QVERIFY(!market.plugins().isEmpty());
        const auto plugin = market.plugins().first();
        QSignalSpy downloaded(&market, &foradeck::PluginMarket::downloaded);
        for (const bool changed : {true, false}) {
            market.download(plugin.package.id);
            network.respond(plugin.manifest);
            network.respond(changed ? plugin.readme + "!" : plugin.readme);
            if (!changed) {
                network.respond("js");
                network.respond("MIT");
            }
            QVERIFY(!market.busy());
            QCOMPARE(downloaded.size(), 1);
            QCOMPARE(downloaded.takeFirst().at(1).toByteArray(), changed ? QByteArray{} : QByteArray("js"));
            QVERIFY(network.requests.isEmpty());
        }
    }

    void distinguishes_invalid_incomplete_and_empty_market_indexes() {
        QString error;
        for (const auto &bytes : {QByteArray(""), QByteArray("invalid"), QByteArray("{}"),
                                  QByteArray(R"({"truncated":false,"tree":[null]})")}) {
            QVERIFY(foradeck::market_index(bytes, error).isEmpty());
            QVERIFY(error.contains("invalid", Qt::CaseInsensitive));
        }
        QVERIFY(foradeck::market_index(R"({"truncated":true,"tree":[]})", error).isEmpty());
        QVERIFY(error.contains("incomplete", Qt::CaseInsensitive));
        QVERIFY(foradeck::market_index(R"({"truncated":false,"tree":[]})", error).isEmpty());
        QVERIFY(error.isEmpty());
    }

    void market_refresh_preserves_the_last_verified_list() {
        MarketNetwork network;
        foradeck::PluginMarket market(nullptr, &network);
        const QByteArray json = R"({"id":"sample.theme","name":"Theme","version":"1","api_version":1,"kind":"js"})";
        const QByteArray readme = "# Theme";
        QJsonArray tree;
        const QMap<QString, QByteArray> files{
            {"manifest.json", json}, {"README.md", readme}, {"main.js", "js"}, {"LICENSE", "MIT"}};
        for (const auto &[file, bytes] : files.asKeyValueRange())
            tree.append(QJsonObject{{"path", "plugins/sample.theme/" + file},
                                    {"mode", "100644"},
                                    {"type", "blob"},
                                    {"sha", QString::fromLatin1(blob_id(bytes))}});
        const auto index = QJsonDocument(QJsonObject{{"truncated", false}, {"tree", tree}}).toJson();
        const auto complete = [&] {
            network.respond(index);
            network.respond(json);
            network.respond(readme);
            QVERIFY(!market.busy());
            QVERIFY(market.error().isEmpty());
            QCOMPARE(market.plugins().size(), 1);
            QVERIFY(!market.plugins().first().read_only);
        };
        market.refresh();
        complete();
        market.refresh();
        network.respond({});
        network.respond({});
        QVERIFY(!market.busy());
        QVERIFY(!market.plugins().first().read_only);
        QSignalSpy downloaded(&market, &foradeck::PluginMarket::downloaded);
        market.download("sample.theme");
        network.respond("js");
        network.respond("MIT");
        QCOMPARE(downloaded.size(), 1);
        QVERIFY(!market.busy());
        for (const auto *name : {"main.js", "LICENSE"}) {
            for (const auto &problem : {QStringLiteral("missing"), QStringLiteral("invalid"),
                                        QStringLiteral("duplicate"), QStringLiteral("absent")}) {
                auto damaged = tree;
                for (qsizetype i = 0; i < damaged.size(); ++i) {
                    auto file = damaged.at(i).toObject();
                    if (!file.value("path").toString().endsWith(name))
                        continue;
                    if (problem == "duplicate")
                        damaged.append(file);
                    else if (problem == "absent")
                        damaged.removeAt(i);
                    else {
                        if (problem == "missing")
                            file.remove("sha");
                        else
                            file.insert("sha", QString(40, 'x'));
                        damaged[i] = file;
                    }
                    break;
                }
                const auto bytes = QJsonDocument(QJsonObject{{"truncated", false}, {"tree", damaged}}).toJson();
                market.refresh();
                network.respond(bytes);
                QCOMPARE(network.requests.size(), 1);
                QCOMPARE(network.requests.first()->url().host(), QStringLiteral("forasource.github.io"));
                network.respond({});
                QCOMPARE(market.plugins().size(), 1);
                QCOMPARE(market.plugins().first().hashes.value(name), blob_id(files.value(name)));
                QVERIFY(market.plugins().first().read_only);
                market.refresh();
                complete();
            }
        }
        for (const auto &failure :
             {QByteArray(""), QByteArray("{}"), QByteArray(R"({"truncated":true,"tree":[]})"), index}) {
            market.refresh();
            QVERIFY(market.busy());
            QCOMPARE(market.plugins().size(), 1);
            network.respond(failure);
            if (failure == index) {
                network.respond(json);
                network.respond(readme + " updated");
            }
            network.respond({});
            QVERIFY(!market.busy());
            QVERIFY(market.error().contains("read-only"));
            QCOMPARE(market.plugins().size(), 1);
            QCOMPARE(market.plugins().first().readme, readme);
            QVERIFY(market.plugins().first().read_only);
            market.download("sample.theme");
            QVERIFY(network.requests.isEmpty());
        }
        market.refresh();
        complete();

        market.refresh();
        network.respond(index);
        QCOMPARE(network.requests.size(), 1);
        QSignalSpy aborted(network.requests.takeFirst(), &QNetworkReply::finished);
        auto *deadline = market.findChild<QTimer *>(QString{}, Qt::FindDirectChildrenOnly);
        QVERIFY(deadline);
        QVERIFY(deadline->isActive());
        deadline->start(1);
        QTRY_COMPARE_WITH_TIMEOUT(network.requests.size(), 1, 1000);
        QCOMPARE(network.requests.first()->url().host(), QStringLiteral("forasource.github.io"));
        network.respond({});
        QVERIFY(!market.busy());
        QCOMPARE(aborted.size(), 1);
        QVERIFY(network.requests.isEmpty());
        QVERIFY(market.error().contains("timed out"));
        QCOMPARE(market.plugins().size(), 1);
        QVERIFY(market.plugins().first().read_only);

        market.refresh();
        network.respond(R"({"truncated":false,"tree":[]})");
        QVERIFY(!market.busy());
        QVERIFY(market.error().isEmpty());
        QVERIFY(market.plugins().isEmpty());
        market.refresh();
        network.respond({});
        network.respond({});
        QVERIFY(!market.busy());
        QVERIFY(!market.error().isEmpty());
        QVERIFY(market.plugins().isEmpty());
        QVERIFY(network.requests.isEmpty());
    }

    void market_filters_paths_and_distinguishes_source_packages() {
        using namespace foradeck;
        QString error;
        QVERIFY(market_index(R"({"truncated":true,"tree":[]})", error).isEmpty());
        QVERIFY(!error.isEmpty());
        QJsonArray tree;
        for (const auto *id : {"vendor.plugin", "..", "nested/sub", "../other", "a\\b"}) {
            for (const auto *name : {"manifest.json.in", "CMakeLists.txt", "README.md", "LICENSE"})
                tree.append(QJsonObject{{"path", QString("plugins/%1/%2").arg(id, name)},
                                        {"mode", "100644"},
                                        {"type", "blob"},
                                        {"sha", QString::fromLatin1(blob_id(name))}});
        }
        const auto plugins =
            market_index(QJsonDocument(QJsonObject{{"truncated", false}, {"tree", tree}}).toJson(), error);
        QVERIFY(error.isEmpty());
        QCOMPARE(plugins.size(), 1);
        auto source = plugins.first();
        QCOMPARE(source.package.id, QStringLiteral("vendor.plugin"));
        QVERIFY(source.raw_url("manifest.json.in").path().endsWith("/main/plugins/vendor.plugin/manifest.json.in"));
        QVERIFY(source.source_only());
        const QByteArray json =
            R"({"id":"vendor.plugin","name":"Native","version":"2","api_version":1,"kind":"cpp","abi":"@foradeck_plugin_abi@","author":"Someone"})";
        const QByteArray readme = "# Native\n\nExample integration.";
        source.hashes["manifest.json.in"] = blob_id(json);
        source.hashes["README.md"] = blob_id(readme);
        QVERIFY(source.read_metadata(json, readme));
        QCOMPARE(source.author, QStringLiteral("Someone"));
        QCOMPARE(source.package.kind, plugin_kind::native);
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        QVERIFY(!install_market_plugin(source, "code", "license", profile.path(), {}).error.isEmpty());
        QVERIFY(scan_plugin_packages(profile.path()).isEmpty());
    }

    void verifies_installs_and_removes_market_package() {
        using namespace foradeck;
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        market_plugin plugin;
        plugin.package.id = "sample.theme";
        const QByteArray json = R"({"id":"sample.theme","name":"Theme","version":"1","api_version":1,"kind":"js"})";
        const QByteArray readme = "# Theme\n\nSample theme.\n\n| Author | ForaSource |\n";
        const QByteArray entry = "/* theme */";
        const QByteArray license = "MIT";
        plugin.hashes = {{"manifest.json", blob_id(json)},
                         {"README.md", blob_id(readme)},
                         {"main.js", blob_id(entry)},
                         {"LICENSE", blob_id(license)}};
        QVERIFY(!plugin.read_metadata(json + " ", readme));
        QVERIFY(!plugin.read_metadata(json, readme + " "));
        QVERIFY(plugin.read_metadata(json, readme));
        QCOMPARE(plugin.author, QStringLiteral("ForaSource"));
        QCOMPARE(plugin.package.kind, plugin_kind::javascript);
        QCOMPARE(plugin.description, QStringLiteral("Sample theme."));
        QVERIFY(!install_market_plugin(plugin, "changed", license, profile.path(), {}).error.isEmpty());
        QVERIFY(scan_plugin_packages(profile.path()).isEmpty());
        QTemporaryDir external;
        QVERIFY(external.isValid());
        QVERIFY(write_file(external.filePath("manifest.json"), json));
        QVERIFY(write_file(external.filePath("main.js"), entry));
        QVERIFY(!install_market_plugin(plugin, entry, license, profile.path(), {external.filePath("manifest.json")})
                     .error.isEmpty());
        auto stale = plugin;
        stale.read_only = true;
        QVERIFY(!install_market_plugin(stale, entry, license, profile.path(), {}).error.isEmpty());
        QVERIFY(scan_plugin_packages(profile.path()).isEmpty());
        const auto installed = install_market_plugin(plugin, entry, license, profile.path(), {});
        QVERIFY2(installed.error.isEmpty(), qPrintable(installed.error));
        const auto found = scan_plugin_packages(profile.path());
        QCOMPARE(found.size(), 1);
        QCOMPARE(verified_plugin_entry(found.first()), entry);
        QCOMPARE(installed.manifest_path, found.first().manifest_path);
        QVERIFY(!install_market_plugin(plugin, entry, license, profile.path(), {}).error.isEmpty());
        const auto extra = profile.filePath("addons/sample.theme/user.txt");
        QVERIFY(write_file(extra, "keep"));
        QVERIFY(!remove_market_plugin(installed, profile.path()));
        QVERIFY(QFile::remove(extra));
        QVERIFY(write_file(profile.filePath("addons/sample.theme/main.js"), "modified"));
        QVERIFY(!remove_market_plugin(installed, profile.path()));
        QVERIFY(write_file(profile.filePath("addons/sample.theme/main.js"), entry));
        QVERIFY(remove_market_plugin(installed, profile.path()));
        QVERIFY(scan_plugin_packages(profile.path()).isEmpty());
        QVERIFY(QFile::exists(external.filePath("manifest.json")));
    }

    void reads_localized_plugin_and_theme_names() {
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        const auto path = profile.filePath("manifest.json");
        QVERIFY(write_file(profile.filePath("main.js"), "/* theme */"));
        QVERIFY(write_file(path, R"({"id":"example","name":"Example","name_ru":"Пример",
            "theme_name":"Twilight","theme_name_ru":"Сумерки","version":"1.0","api_version":1,"kind":"js"})"));
        const auto package = foradeck::read_plugin_package(path);
        QVERIFY2(package.error.isEmpty(), qPrintable(package.error));
        QCOMPARE(package.display_name("en"), QStringLiteral("Example"));
        QCOMPARE(package.display_name("ru"), QStringLiteral("Пример"));
        QCOMPARE(package.theme_display_name("en"), QStringLiteral("Twilight"));
        QCOMPARE(package.theme_display_name("ru"), QStringLiteral("Сумерки"));

        QVERIFY(write_file(path, R"({"id":"example","name":"Example","version":"1.0","api_version":1,"kind":"js"})"));
        const auto legacy = foradeck::read_plugin_package(path);
        QVERIFY(legacy.error.isEmpty());
        QVERIFY(legacy.icon.isNull());
        QCOMPARE(legacy.display_name("ru"), QStringLiteral("Example"));
        QCOMPARE(legacy.theme_display_name("ru"), QStringLiteral("Example"));
    }

    void manifest_icons_accept_only_bounded_static_pngs() {
        const auto png = [](int width, int height, bool noisy = false) {
            QImage image(width, height, QImage::Format_ARGB32);
            image.fill(qRgba(15, 70, 120, 128));
            if (noisy) {
                QRandomGenerator random(42);
                for (int y = 0; y < height; ++y)
                    for (int x = 0; x < width; ++x)
                        image.setPixel(x, y, random.generate());
            }
            image.setText("Description", "Metadata");
            QBuffer buffer;
            if (!buffer.open(QIODevice::WriteOnly) || !image.save(&buffer, "PNG"))
                return QByteArray{};
            return buffer.data();
        };
        const auto uri = [](const QByteArray &bytes) {
            return QStringLiteral("data:image/png;base64,") + QString::fromLatin1(bytes.toBase64());
        };
        const auto parse = [](const QJsonValue &icon) {
            const QJsonObject manifest{{"id", "example"},  {"name", "Example"}, {"version", "1"},
                                       {"api_version", 1}, {"kind", "js"},      {"icon", icon}};
            return foradeck::parse_plugin_manifest(QJsonDocument(manifest).toJson());
        };
        const auto bytes = png(256, 1);
        const auto package = parse(uri(bytes));
        QVERIFY2(package.error.isEmpty(), qPrintable(package.error));
        QCOMPARE(package.icon.size(), QSize(256, 1));
        QCOMPARE(package.icon.pixel(0, 0), qRgba(15, 70, 120, 128));
        QVERIFY(package.icon.textKeys().isEmpty());
        QVERIFY(!parse(QJsonValue::Null).error.isEmpty());
        QVERIFY(!parse(1).error.isEmpty());

        auto animated = bytes;
        // APNG animation control chunk immediately after IHDR.
        animated.insert(33, QByteArray::fromHex("000000086163544c0000000200000000f38d9370"));
        const auto oversized = png(96, 96, true);
        QVERIFY(oversized.size() > 32 * 1024 && oversized.size() < 48 * 1024);
        for (const auto &invalid : {QString{}, QStringLiteral("file.png"), QStringLiteral("https://example.org/i.png"),
                                    uri("<svg/>"), uri(bytes) + '\n', uri(bytes) + '=', uri(bytes.chopped(1)),
                                    uri(animated), uri(png(257, 1)), uri(png(1, 257)), uri(oversized)}) {
            const auto rejected = parse(invalid);
            QVERIFY(!rejected.error.isEmpty());
            QVERIFY(rejected.icon.isNull());
        }
    }

    void format_controls_in_supplementary_planes_are_not_visible_names() {
        QJsonObject manifest{{"id", "example"},
                             {"name", QStringLiteral("Пример \U0001F345")},
                             {"version", "1"},
                             {"api_version", 1},
                             {"kind", "js"}};
        const auto check = [&] { return foradeck::parse_plugin_manifest(QJsonDocument(manifest).toJson()).error; };
        QVERIFY(check().isEmpty());
        manifest["name_ru"] = QStringLiteral("Test\U000E0001");
        QVERIFY(!check().isEmpty());
    }

    void accepts_only_declared_entry_bytes() {
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        const QDir root(profile.path());
        QVERIFY(root.mkpath("addons/example"));
        const auto directory = root.filePath("addons/example/");
        QVERIFY(write_file(directory + "manifest.json",
                           R"({"id":"example","name":"Example","version":"1.0","api_version":1,"kind":"js"})"));
        QVERIFY(write_file(directory + "main.js", "/* approved */"));

        const auto packages = foradeck::scan_plugin_packages(profile.path());
        QCOMPARE(packages.size(), 1);
        QVERIFY(packages.front().error.isEmpty());
        QCOMPARE(foradeck::verified_plugin_entry(packages.front()), QByteArray("/* approved */"));

        QVERIFY(write_file(directory + "main.js", "/* replaced */"));
        QVERIFY(foradeck::verified_plugin_entry(packages.front()).isNull());
    }

    void rejects_incompatible_native_abi_before_reading_entry() {
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        const auto path = QDir(profile.path()).filePath("manifest.json");
        QVERIFY(write_file(
            path, R"({"id":"example","name":"Example","version":"1.0","api_version":1,"kind":"cpp","abi":"wrong"})"));
        const auto package = foradeck::read_plugin_package(path);
        QCOMPARE(package.kind, foradeck::plugin_kind::native);
        QVERIFY(package.error.contains("ABI"));
        QVERIFY(package.digest.isEmpty());
    }

    void duplicate_package_ids_are_rejected() {
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        const QDir root(profile.path());
        for (const auto &folder : {QStringLiteral("first"), QStringLiteral("second")}) {
            QVERIFY(root.mkpath("addons/" + folder));
            const auto directory = root.filePath("addons/" + folder + '/');
            const auto api = folder == "first" ? "2" : "1";
            QVERIFY(write_file(directory + "manifest.json",
                               QByteArray(R"({"id":"duplicate","name":"Example","version":"1.0","api_version":)") +
                                   api + R"(,"kind":"js"})"));
            QVERIFY(write_file(directory + "main.js", "/* example */"));
        }
        const auto packages = foradeck::scan_plugin_packages(profile.path());
        QCOMPARE(packages.size(), 2);
        for (const auto &package : packages)
            QVERIFY(!package.error.isEmpty());
    }

    void rejects_non_utf8_scripts() {
        QTemporaryDir profile;
        QVERIFY(profile.isValid());
        const QDir root(profile.path());
        QVERIFY(root.mkpath("addons/example"));
        const auto directory = root.filePath("addons/example/");
        QVERIFY(write_file(directory + "manifest.json",
                           R"({"id":"example","name":"Example","version":"1.0","api_version":1,"kind":"js"})"));
        for (const auto *suffix : {"c328", "c3", "e282", "00", "e282ac"}) {
            const auto bytes = "// " + QByteArray::fromHex(suffix);
            QVERIFY(write_file(directory + "main.js", bytes));
            const auto packages = foradeck::scan_plugin_packages(profile.path());
            QCOMPARE(packages.size(), 1);
            const bool valid = QByteArrayView(suffix) == "e282ac";
            QCOMPARE(packages.front().error.isEmpty(), valid);
            QCOMPARE(foradeck::verified_plugin_entry(packages.front()), valid ? bytes : QByteArray{});
        }
    }
};

QTEST_GUILESS_MAIN(PluginPackageTest)
#include "plugin_package_test.moc"
