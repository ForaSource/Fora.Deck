#ifndef FORADECK_FILE_MANAGER_FIXTURE_H
#define FORADECK_FILE_MANAGER_FIXTURE_H

#include <utility>

#include "FileManager.h"

// Install before constructing a manager, including one created by DesktopService during profile startup.
class FileManagerFixture {
    FileManager::scan_provider previous;

public:
    explicit FileManagerFixture(QStringList roots = {}, QStringList personal = {})
        : previous(FileManager::scan_sources) {
        for (auto &path : roots)
            path = FileManager::saved_path_identity(path);
        for (auto &path : personal)
            path = FileManager::saved_path_identity(path);
        FileManager::scan_sources = [roots = std::move(roots), personal = std::move(personal)] {
            return qMakePair(roots, personal);
        };
    }
    ~FileManagerFixture() { FileManager::scan_sources = std::move(previous); }
    FileManagerFixture(const FileManagerFixture &) = delete;
    FileManagerFixture &operator=(const FileManagerFixture &) = delete;
    static void inspect(FileManager &manager, std::function<void(const QString &)> observer) {
        manager.inspect_index_path = std::move(observer);
    }
    static void scan(FileManager &manager, const QStringList &roots) { manager.start_scan(roots); }
    static bool queued_refresh(const FileManager &manager) { return manager.rescan_pending; }
    static bool permits_drive_change(const FileManager &manager) { return manager.pending_volume_change; }
};

#endif
