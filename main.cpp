#include <memory>
#include <QApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QLocalServer>
#include <QLockFile>
#include <QMessageBox>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTimer>
#include <string_view>
#include <utility>

#include "Database.h"
#include "desktop/appearance.h"
#include "desktop/DesktopService.h"
#include "desktop/localization.h"
#include "desktop/MainWindow.h"
#include "desktop/PlatformIntegration.h"
#include "desktop/PluginRunner.h"
#include "desktop/workspace_automation.h"
#include "src/ApplicationPaths.h"
#include "src/LaunchArguments.h"
#include "src/MetadataService.h"
#include "src/PathHelpers.h"
#include "src/PluginMcp.h"
#include "src/ProfileBackup.h"

int main(int argc, char *argv[]) {
    // Handle stdio before Qt parses desktop flags, opens a profile or contacts a running instance.
    for (int i = 1; i < argc; ++i) {
        if (std::string_view(argv[i]) == "--mcp") {
            QString connection;
            if (argc == 4 && i == 1 && std::string_view(argv[2]) == "--connect") {
                connection = QString::fromLatin1(argv[3]);
                if (!QRegularExpression(R"(\A[0-9a-f]{32}\z)").match(connection).hasMatch())
                    return 2;
            } else if (argc != 2)
                return 2;
            QCoreApplication server(argc, argv);
            server.setApplicationVersion(FORADECK_VERSION);
            return foradeck::run_plugin_mcp(connection);
        }
    }
    const QDeadlineTimer theme_deadline(2000, Qt::PreciseTimer);
#ifdef Q_OS_LINUX
    // Capture before Qt can consume the startup token while creating native windows.
    const auto activation_token = qgetenv("XDG_ACTIVATION_TOKEN");
    qunsetenv("XDG_ACTIVATION_TOKEN");
#else
    const QByteArray activation_token;
#endif
    QApplication application(argc, argv);
    if (application.arguments().mid(1) == QStringList{"--check-plugin-sandbox"}) {
        PluginRunner runner;
        int result = 1;
        bool published = false;
        QObject::connect(&runner, &PluginRunner::message, &application, [&](const QJsonObject &message) {
            if (message.value("method") == "ui.themes.publish") {
                published = true;
                runner.send({{"id", message.value("id")}, {"result", QJsonObject{}}});
            }
        });
        QObject::connect(&runner, &PluginRunner::ready, &application, [&] {
            result = published ? 0 : 1;
            if (!published)
                qCritical("The plugin did not publish its theme.");
            application.quit();
        });
        QObject::connect(&runner, &PluginRunner::failed, &application, [&](const QString &reason) {
            result = 1;
            qCritical().noquote() << reason;
            application.quit();
        });
        QTimer::singleShot(12000, &application, [&] {
            qCritical("The plugin sandbox check timed out.");
            application.quit();
        });
        if (runner.start(R"(foradeck.ui.themes.publish({palette: {
                background: "#ffffff", surface: "#eeeeee", text: "#111111",
                accent: "#303070", accentText: "#ffffff"
            }});)"))
            application.exec();
        return result;
    }
    Localization localization;
    localization.apply();
    application.setOrganizationName("Fora.Deck");
    application.setApplicationName("foradeck");
    application.setApplicationDisplayName("Fora.Deck");
    application.setDesktopFileName("io.github.ForaSource.ForaDeck");
    application.setApplicationVersion(FORADECK_VERSION);
    application.setWindowIcon(appearance::logo());
    application.setQuitOnLastWindowClosed(false);
    application.setStyle("Fusion");
    const auto arguments = application.arguments().mid(1);
    const bool temporary_profile = arguments.contains("--check-startup");
    const bool installed_startup = arguments.contains("--check-installed-startup");
    const bool check_startup = application_paths::startup_check();
    const bool portable = application_paths::portable_mode();
    if (installed_startup) {
#ifdef Q_OS_WIN
        const auto root = arguments.value(1);
        if (arguments.size() != 2 || arguments.front() != "--check-installed-startup" || portable ||
            !QDir::isAbsolutePath(root) || !QFileInfo(root).isDir() ||
            normalized_path(root) != normalized_path(qEnvironmentVariable("LOCALAPPDATA"))) {
            qCritical(
                "Specify --check-installed-startup with a disposable LOCALAPPDATA directory and an installed app.");
            return 2;
        }
#else
        qCritical("--check-installed-startup is available only on Windows.");
        return 2;
#endif
    }
    const auto invocation = foradeck::startup_request(arguments, activation_token);
    if (!invocation) {
        qCritical("Specify one command and a positive persistent target ID.");
        return 2;
    }
    std::unique_ptr<QTemporaryDir> startup_profile;
    try {
        if (temporary_profile) {
            startup_profile = std::make_unique<QTemporaryDir>();
            if (!startup_profile->isValid())
                throw std::runtime_error(QCoreApplication::translate(
                                             "Fora.Deck", "Could not create a temporary profile for the startup check.")
                                             .toStdString());
        }
        const auto appimage = temporary_profile ? QString{} : application_paths::appimage_file();
        const auto installed_database =
            (portable || temporary_profile) ? QString{} : path_text(Database::get_database_path());
        const auto profile = temporary_profile     ? startup_profile->path()
                             : !appimage.isEmpty() ? appimage + ".data"
                             : portable            ? application.applicationDirPath() + "/data"
                                                   : QFileInfo(installed_database).absolutePath();
        const auto database_path = installed_database.isEmpty() ? profile + "/foradeck.db" : installed_database;
        const auto ensure_directory = [](const QString &path) {
            if (!QDir().mkpath(path))
                throw std::runtime_error(
                    QCoreApplication::translate("Fora.Deck", "Could not create the Fora.Deck settings folder.")
                        .toStdString());
        };
        const auto lock_error = [] {
            return std::runtime_error(
                QCoreApplication::translate(
                    "Fora.Deck", "Could not write the Fora.Deck profile lock file. Check access permissions.")
                    .toStdString());
        };
        if (!installed_database.isEmpty() && !QFileInfo::exists(profile)) {
            // The migration publishes the whole directory at once, so its lock must live beside it.
            ensure_directory(QFileInfo(profile).absolutePath());
            QLockFile initialization_lock(profile + ".init.lock");
            initialization_lock.setStaleLockTime(0);
            if (!initialization_lock.tryLock(5000)) {
                if (initialization_lock.error() != QLockFile::LockFailedError)
                    throw lock_error();
                throw std::runtime_error(
                    QCoreApplication::translate("Fora.Deck",
                                                "Another instance of Fora.Deck is starting or not responding.")
                        .toStdString());
            }
            ProfileBackup::migrate_storage(database_path, false);
            ensure_directory(profile);
        } else {
            ensure_directory(profile);
        }
        const auto profile_identity = normalized_path(QFileInfo(profile).canonicalFilePath());
        const auto server_name =
            "foradeck-" +
            QString::fromLatin1(
                QCryptographicHash::hash(profile_identity.toUtf8(), QCryptographicHash::Sha256).toHex().left(24));
        QLockFile instance_lock(profile + "/instance.lock");
        instance_lock.setStaleLockTime(0);
        if (!instance_lock.tryLock(arguments.contains("--wait-for-profile") ? 5000 : 0)) {
            if (instance_lock.error() != QLockFile::LockFailedError)
                throw lock_error();
            if (installed_startup) {
                qCritical("The installed startup check requires exclusive access to its profile.");
                return 1;
            }
            const auto delivery = foradeck::forward_startup_request(server_name, *invocation);
            if (delivery == foradeck::startup_delivery::queued)
                return 0;
            if (delivery == foradeck::startup_delivery::rejected) {
                qCritical("The running Fora.Deck instance rejected the local command.");
                return 2;
            }
            qCritical("%s", qPrintable(QCoreApplication::translate(
                                "Fora.Deck", "Another instance of Fora.Deck is starting or not responding.")));
            return 1;
        }
        if (!check_startup && portable)
            ProfileBackup::migrate_storage(database_path, true);
        ProfileBackup::recover(database_path, profile + "/settings.ini");
        QSettings language_settings(profile + "/settings.ini", QSettings::IniFormat);
        localization.apply(language_settings.value("interface/language", "system").toString());
        QString reconciliation_error;
        if (!check_startup && language_settings.value("profile/autostart_pending", false).toBool()) {
            if (desktop_platform::set_autostart(language_settings.value("behavior/autostart", false).toBool(),
                                                reconciliation_error)) {
                language_settings.remove("profile/autostart_pending");
                language_settings.sync();
            }
        }
        QLocalServer::removeServer(server_name);
        QLocalServer server;
        server.setSocketOptions(QLocalServer::UserAccessOption);
        if (!server.listen(server_name))
            throw std::runtime_error(
                QCoreApplication::translate("Fora.Deck", "Could not open the Fora.Deck local channel.").toStdString());
#ifdef Q_OS_WIN
        if (!check_startup && !arguments.contains("--safe-mode"))
            metadata_service::enable_client();
#endif
        // Portable mode and startup checks use their own directory without replacing the child process environment.
        desktop_environment environment;
#ifdef Q_OS_WIN
        if (!check_startup)
            environment.search_backdrop = desktop_platform::search_backdrop;
#endif
        DesktopService service(nullptr, profile, database_path, nullptr, std::move(environment));
        if (!service.settings.isWritable())
            throw std::runtime_error(
                QCoreApplication::translate("Fora.Deck", "Cannot write Fora.Deck settings. Choose a writable folder.")
                    .toStdString());
        MainWindow window(service);
        if (!check_startup)
            service.start_discovery_watch();
        const auto handle_invocation = [&window, &service](const QJsonObject &request) {
            const auto command = request.value("command").toString();
            if (command == "show" || command == "overlay") {
                window.show_requested(command == "overlay", request.value("activation_token").toString().toUtf8());
            } else if (command == "launch" || command == "scenario") {
                bool valid = false;
                const auto id = request.value("id").toString().toLongLong(&valid);
                if (!valid || id <= 0)
                    return;
                const auto run = [&service, id, command] {
                    if (command == "launch")
                        service.launch(id);
                    else
                        service.run_scenario(id);
                };
                if (service.is_ready())
                    run();
                else {
                    auto connection = std::make_shared<QMetaObject::Connection>();
                    *connection = QObject::connect(&service, &DesktopService::catalog_changed, &service,
                                                   [&service, connection, run] {
                                                       if (service.is_ready()) {
                                                           QObject::disconnect(*connection);
                                                           run();
                                                       }
                                                   });
                }
            }
        };
        if (!reconciliation_error.isEmpty())
            QTimer::singleShot(0, &service, [&service, reconciliation_error] { service.notify(reconciliation_error); });
        if (check_startup) {
            QObject::connect(&service, &DesktopService::catalog_changed, &application, [&] {
                if (service.is_ready()) {
                    QTimer::singleShot(0, &application, [&] { application.exit(window.isVisible() ? 0 : 1); });
                } else if (installed_startup && !service.is_opening() && !service.library_error().isEmpty()) {
                    qCritical("%s", qPrintable(service.library_error()));
                    application.exit(1);
                }
            });
            QObject::connect(&service, &DesktopService::message, &application, [&](const QString &message) {
                qCritical("%s", qPrintable(message));
                application.exit(1);
            });
            QTimer::singleShot(30000, &application, [&] {
                qCritical("Startup check timed out.");
                application.exit(installed_startup ? 3 : 1);
            });
        }
        if (!installed_startup)
            foradeck::accept_startup_requests(server, window, [&window, handle_invocation](QJsonObject request) {
                QTimer::singleShot(0, &window,
                                   [handle_invocation, request = std::move(request)] { handle_invocation(request); });
            });
        window.start(activation_token, theme_deadline);
        if (!check_startup && arguments.contains("--background") && !arguments.contains("--wait-for-profile") &&
            !service.safe_mode() && invocation->value("command") == "show")
            schedule_login_workspace(service);
        if (invocation->value("command") == "launch" || invocation->value("command") == "scenario")
            handle_invocation(*invocation);
        return application.exec();
    } catch (const std::exception &error) {
        if (check_startup)
            qCritical("%s", error.what());
        else
            QMessageBox::critical(nullptr, QCoreApplication::translate("Fora.Deck", "Fora.Deck error"),
                                  QString::fromUtf8(error.what()));
        return 1;
    }
}
