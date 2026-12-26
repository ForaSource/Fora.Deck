#ifndef FORADECK_DESKTOP_FIXTURE_H
#define FORADECK_DESKTOP_FIXTURE_H

#include <memory>
#include <QAction>
#include <QDir>
#include <QFile>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QtTest>

#include "DesktopService.h"
#include "MainWindow.h"

inline void capture_widget(QWidget *widget, const QString &filename) {
    const auto directory = qEnvironmentVariable("FORADECK_TEST_CAPTURES");
    if (!directory.isEmpty())
        QVERIFY(widget->grab().save(QDir(directory).filePath(filename)));
}

class TestDesktop {
    QTemporaryDir profile;

public:
    std::unique_ptr<DesktopService> service;
    std::unique_ptr<MainWindow> window;

    explicit TestDesktop(std::unique_ptr<WorkspaceCoordinator> coordinator = {}) {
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
        reopen(std::move(coordinator));
    }

    void reopen(std::unique_ptr<WorkspaceCoordinator> coordinator = {}) {
        window.reset();
        service.reset();
        service = std::make_unique<DesktopService>(nullptr, profile.path(), profile.filePath("library.sqlite"),
                                                   std::move(coordinator));
        window = std::make_unique<MainWindow>(*service);
        window->show();
    }

    void enable_file_search() {
        QStringList exclusions;
        for (const auto location :
             {QStandardPaths::DesktopLocation, QStandardPaths::DocumentsLocation, QStandardPaths::DownloadLocation})
            exclusions.append(QStandardPaths::writableLocation(location));
        service->files->configure(file_search_mode::basic, {}, exclusions);
        service->set_searching_files(true);
    }

    void index_fixture(const QString &source) {
        // Basic mode also walks mounted drives. Keep the fixture on its real volume, without timing the
        // contents of unrelated devices (notably the host driver tree mounted inside WSL).
        const auto path = FileManager::saved_path_identity(source);
        auto exclusions = FileManager::volume_roots();
        exclusions.removeIf([&](const QString &root) {
            return path == root || path.startsWith(root.endsWith('/') ? root : root + '/');
        });
        for (const auto location :
             {QStandardPaths::DesktopLocation, QStandardPaths::DocumentsLocation, QStandardPaths::DownloadLocation})
            exclusions.append(QStandardPaths::writableLocation(location));
        service->files->configure(file_search_mode::basic, {source}, exclusions);
    }

    QString file(const QString &name, const QByteArray &data) {
        QFile fixture(profile.filePath(name));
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
        return file(name + ".cmd", "@echo off\r\n");
#else
        const auto path = file(name, "#!/bin/sh\nexit 0\n");
        if (!QFile::setPermissions(path, QFile::permissions(path) | QFileDevice::ExeOwner))
            return {};
        return path;
#endif
    }
};

#endif
