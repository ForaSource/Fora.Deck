#ifndef FORADECK_DESKTOP_FIXTURE_H
#define FORADECK_DESKTOP_FIXTURE_H

#include <atomic>
#include <memory>
#include <QAction>
#include <QDir>
#include <QFile>
#include <QSettings>
#include <QTemporaryDir>
#include <QtTest>
#include <stdexcept>

#include "DesktopService.h"
#include "MainWindow.h"
#include "PathHelpers.h"
#include "PlatformIntegration.h"
#include "system_monitor.h"
#include "workspace_window_fixture.h"

inline QString checked_fixture_path(const auto &directory) {
    // An empty path selects the user's default profile in DesktopService.
    if (!directory.isValid() || directory.path().isEmpty())
        throw std::runtime_error("Cannot create a temporary desktop profile");
    return directory.path();
}

inline desktop_environment fixture_environment() {
    desktop_environment environment;
    environment.launcher = [](const app_record &, Application::launch_mode) -> qint64 {
        throw std::runtime_error("Unexpected application launch");
    };
    environment.window_backend = std::make_unique<FakeBackend>(workspace_desktop{});
    environment.process_sampler = [](const QVector<app_record> &, bool, bool) { return Heartbeat::process_snapshot{}; };
    environment.steam_roots = {QStringLiteral(":/fixtures/steam")};
    environment.file_handler = [](const QString &) { return desktop_platform::file_association{}; };
    return environment;
}

inline Heartbeat::process_snapshot fixture_running_processes(const QVector<app_record> &records, bool memory,
                                                             bool cpu) {
    Heartbeat::process_snapshot snapshot;
    for (const auto &record : records)
        if (record.path == QCoreApplication::applicationFilePath())
            snapshot.insert(normalized_path(record.path), {{42, 1, cpu ? 1.0 : -1, memory ? 1000000 : -1}});
    return snapshot;
}

inline DesktopService &install_fixture_monitor(DesktopService &service, bool include_path = true) {
    monitor_environment environment;
    environment.sample_system = [tick = 0, include_path](bool memory, bool cpu) mutable {
        ++tick;
        Heartbeat::system_sample sample;
        sample.available = true;
        sample.cpu_seconds = cpu ? tick * 20.0 : -1;
        sample.idle_seconds = cpu ? tick * 10.0 : -1;
        sample.memory_bytes = memory ? 6400000000LL : -1;
        sample.total_memory_bytes = memory ? 16000000000LL : -1;
        const auto path = QCoreApplication::applicationFilePath();
        // A name-only sample exercises the fallback icon without looking up an executable on the host.
        sample.processes.append({{42, 1, cpu ? double(tick) : -1, memory ? 1000000 : -1},
                                 QFileInfo(path).fileName(),
                                 include_path ? path : QString{}});
        return sample;
    };
    environment.can_control = [](quint32, quint64, const QString &) { return false; };
    environment.terminate_one = environment.can_control;
    new SystemMonitor(service, std::make_unique<FakeBackend>(workspace_desktop{}), std::move(environment));
    return service;
}

inline void capture_widget(QWidget *widget, const QString &filename) {
    const auto directory = qEnvironmentVariable("FORADECK_TEST_CAPTURES");
    if (!directory.isEmpty())
        QVERIFY(widget->grab().save(QDir(directory).filePath(filename)));
}

class TestDesktop {
    QTemporaryDir profile;
    const QString profile_path = checked_fixture_path(profile);

public:
    const QString file_root = profile.filePath("files");
    std::atomic_int launch_requests{0};
    std::atomic<qint64> last_launch{0};
    std::atomic_bool reject_launch{false};
    std::unique_ptr<DesktopService> service;
    std::unique_ptr<MainWindow> window;

    explicit TestDesktop(std::unique_ptr<WorkspaceCoordinator> coordinator = {}) {
        if (!QDir().mkpath(file_root))
            throw std::runtime_error("Cannot create the temporary file search root");
        QSettings settings(profile.filePath("settings.ini"), QSettings::IniFormat);
        settings.setValue("onboarding/completed", false);
        settings.setValue("appearance/animations", false);
        settings.setValue("appearance/theme", qEnvironmentVariable("FORADECK_TEST_THEME", "dark"));
        const auto scale = qEnvironmentVariableIntValue("FORADECK_TEST_SCALE");
        settings.setValue("appearance/text_scale", scale > 0 ? scale : 100);
        settings.setValue("shortcuts/global", "");
        settings.setValue("shortcuts/overlay", "");
        settings.setValue("search/overlay_rows", 7);
        settings.sync();
        if (settings.status() != QSettings::NoError)
            throw std::runtime_error("Cannot initialize the temporary desktop profile");
        reopen(std::move(coordinator));
    }

    void reopen(std::unique_ptr<WorkspaceCoordinator> coordinator = {}) {
        window.reset();
        service.reset();
        auto environment = fixture_environment();
        environment.launcher = [this](const app_record &record, Application::launch_mode) -> qint64 {
            last_launch = record.id;
            ++launch_requests;
            if (reject_launch)
                throw std::runtime_error("Fixture launch rejected");
            return 0;
        };
        environment.process_sampler = fixture_running_processes;
        service = std::make_unique<DesktopService>(nullptr, profile_path, profile.filePath("library.sqlite"),
                                                   std::move(coordinator), std::move(environment));
        install_fixture_monitor(*service);
        window = std::make_unique<MainWindow>(*service);
        window->show();
    }

    void enable_file_search() {
        index_fixture(file_root);
        service->set_searching_files(true);
    }

    void index_fixture(const QString &source) { service->files->configure(file_search_mode::selected, {source}, {}); }

    QString file(const QString &name, const QByteArray &data) {
        QFile fixture(QDir(file_root).filePath(name));
        if (!fixture.open(QIODevice::WriteOnly) || fixture.write(data) != data.size())
            return {};
        return fixture.fileName();
    }

    void trigger(const QString &name) {
        if (auto *action = window->findChild<QAction *>(name))
            action->trigger();
    }

    QString application_file(const QString &name) {
#ifdef Q_OS_WIN
        return file(name + ".cmd", "REM Fixture only\r\n");
#else
        const auto path = file(name, "Fixture only\n");
        if (path.isEmpty() || !QFile::setPermissions(path, QFile::permissions(path) | QFileDevice::ExeOwner))
            return {};
        return path;
#endif
    }
};

#endif
