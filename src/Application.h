#ifndef FORADECK_APPLICATION_H
#define FORADECK_APPLICATION_H

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <iosfwd>
#include <memory>
#include <QHash>
#include <QProcessEnvironment>
#include <QSet>
#include <QStorageInfo>
#include <QVariantMap>
#include <string>

#include "CatalogTypes.h"

class QFileInfo;
struct workspace_browser_set;

class Application {
private:
    std::uint32_t pid = 0;
    // Copies share a Windows handle or a Linux PID/starttime pair that guards against PID reuse.
    std::shared_ptr<void> process_handle;
    std::string file_title = "";
    std::filesystem::path file_path = "~";
    static std::string read_application_name(const std::filesystem::path &executable_path);
    void set_empty() {
        this->file_title = "";
        this->file_path = "";
    }

public:
    enum class launch_mode { launch, activate, new_instance, elevated, activate_only };
    static QString target_kind(const app_record &record);
    static bool file_target(const app_record &record);
    static QString process_path(const app_record &record);
    static QString application_path(const app_record &record);
    static void validate_stored_launch_target(const app_record &record);
    static void validate_launch_target(const app_record &record);
    static QString launch_key(const app_record &record);
    static QString target_key(const app_record &record);
    static bool target_available(const app_record &record);
    static bool volume_unavailable(const app_record &record, const QStringList &known_volume_roots,
                                   const QVariantMap &verified_locations,
                                   QHash<QString, QStorageInfo> *poll_volumes = nullptr);
    static bool definitely_removed(const app_record &record, const QStringList &known_volume_roots,
                                   const QVariantMap &verified_locations);
    static QString removal_reason(const app_record &record, const QStringList &known_volume_roots,
                                  const QVariantMap &verified_locations);
    static bool requires_fresh_launch(const app_record &record);
    static QString configured_arguments(const app_record &record);
    static bool valid_launch_profile_id(const QString &profile);
    static QVector<launch_profile> launch_modes(const app_record &record);
    static QString browser_family(const app_record &record);
    static void validate_workspace_browser_arguments(const app_record &record);
    static app_record with_workspace_browser_set(const app_record &record, const QString &profile,
                                                 const workspace_browser_set &set);
    static QVector<launch_profile> launch_profiles(const app_record &record);
    static app_record with_launch_profile(const app_record &record, const QString &profile);
    static app_record with_arguments(const app_record &record, const QStringList &arguments);
#ifdef Q_OS_WIN
    using package_lookup = std::function<std::optional<QStringList>(const QString &family)>;
    static QVector<path_relocation> windows_updates(const QVector<app_record> &applications,
                                                    const QVector<app_record> &discovered, QSet<qint64> &pending,
                                                    const package_lookup &lookup = {});
    static bool windows_aumid_available(const QString &aumid);
    static QStringList windows_steam_roots();
    static bool is_windows_launch_file(const QFileInfo &info);
#endif
    static QVector<app_record> discover_system(QVector<discovery_issue> &issues, const std::atomic_bool &cancelled,
                                               const std::function<void(const discovery_progress &)> &progress = {});
    static QVector<app_record> discover_steam(QVector<discovery_issue> &issues, const std::atomic_bool &cancelled,
                                              const std::function<void(const discovery_progress &)> &progress = {});
    // Explicit roots also support portable Steam installations without registry entries.
    static QVector<app_record> discover_steam(const QStringList &roots, QVector<discovery_issue> &issues,
                                              const std::atomic_bool &cancelled,
                                              const std::function<void(const discovery_progress &)> &progress = {});
    static bool resolve_steam_application(app_record &record, const QStringList &roots = {});
    static QStringList steam_directories(const std::atomic_bool &cancelled);
    static QString current_steam_manifest(const app_record &record);
    static qint64 launch_application(const app_record &record, launch_mode mode);
#ifdef Q_OS_LINUX
    // Only identities that can be observed without collecting process arguments.
    static QString observation_path(const app_record &record);
    // Return the default working directory only when launching through Exec.
    static QString validate_desktop_launch(const app_record &record);
    static QByteArray desktop_digest(const QString &path);
#endif
    static QString new_instance_error(const app_record &record);
    static bool is_application_file_candidate(const QFileInfo &info);
    static app_record resolve_application(const QString &path);
    static discovery_inventory discover(bool system, bool user, const std::atomic_bool &cancelled,
                                        const std::function<void(const discovery_progress &)> &progress = {});
    static discovery_inventory discover(const discovery_sources &sources, const std::atomic_bool &cancelled,
                                        const std::function<void(const discovery_progress &)> &progress = {});
    static QStringList discovery_directories(const discovery_sources &sources);
    static bool discovery_incomplete_for(const app_record &record, const QSet<discovery_source_kind> &sources);
#ifdef __linux__
    static QProcessEnvironment environment();
    static QString icon_name(const QString &path);
    static QSet<quint32> matching_processes(const app_record &record);
    static bool set_autostart(bool enabled, QString &error);
#endif
    std::uint32_t get_pid() const noexcept;
    std::string get_file_title() const { return this->file_title; }
    std::filesystem::path get_file_path() const { return this->file_path; }

    void set_executable(std::filesystem::path const &file_path);
    // On Windows, return 0 if Shell opened the application without an available new process PID.
    std::uint32_t launch();
    std::uint32_t launch(const std::wstring &arguments, const std::filesystem::path &working_directory);

    Application();
    explicit Application(const std::string &file_title, const std::filesystem::path &executable_path);
    explicit Application(const std::filesystem::path &executable_path);

    friend bool operator==(const Application &a, const Application &b) {
        return (a.file_path == b.file_path && a.file_title == b.file_title);
    }
};

std::ostream &operator<<(std::ostream &stream, const Application &application);

#endif //FORADECK_APPLICATION_H
