#ifndef FORADECK_CATALOG_TYPES_H
#define FORADECK_CATALOG_TYPES_H

#include <atomic>
#include <optional>
#include <QByteArray>
#include <QFlags>
#include <QHash>
#include <QMetaType>
#include <QSet>
#include <QStringList>
#include <QVector>
#include <stdexcept>

#include "FileCollection.h"
#include "WorkspaceTypes.h"

namespace catalog_limits {
inline constexpr qint64 json_bytes = 32 * 1024 * 1024;
inline constexpr qsizetype applications = 50000;
inline constexpr qsizetype text_length = 32768;
inline constexpr qsizetype tags_per_application = 256;
}

inline bool valid_tag_name(const QString &tag) {
    if (tag.isEmpty() || tag.size() > 64)
        return false;
    for (const auto character : tag)
        if (character.isNull() || character.isSpace() || character == ',' || character == '#')
            return false;
    return true;
}

inline QString tag_name_key(const QString &tag) {
    return tag.normalized(QString::NormalizationForm_C).toCaseFolded();
}

inline bool has_tag(const QStringList &tags, const QString &tag) {
    const auto key = tag_name_key(tag);
    for (const auto &name : tags)
        if (tag_name_key(name) == key)
            return true;
    return false;
}

struct app_record {
    qint64 id = 0;
    qint64 target_id = 0;
    qint64 configuration_id = 0;
    QString name;
    QString path;
    QString target_kind;
    QString installation_directory;
    QString executable_path;
    QString icon_path;
    QString arguments;
    QString default_launch_profile;
    QString working_directory;
    QStringList tags;
    QStringList aliases;
    bool favorite = false;
    bool available = true;
    bool volume_unavailable = false;
    bool running = false;
    // Transient process measurements; negative values mean unavailable or disabled.
    double cpu_percent = -1;
    qint64 memory_bytes = -1;
    QString new_instance_error;
    QString discovery_source;
    QStringList discovery_sources;
    qint64 last_launch = 0;
    qint64 launch_count = 0;
    // Transient inventory evidence; never persisted as application metadata.
    QString removal_reason;
    // Valid only for the approved launch, never part of the stored card.
    QByteArray approved_desktop_digest{};
};

struct usage_record {
    qint64 count = 0;
    qint64 last_used = 0;
};

struct discovery_progress {
    int percent = -1;
    qsizetype processed = 0;
    qsizetype total = 0;
    QString stage;
};

enum class discovery_issue_kind { skipped, duplicate, error, missing_target };

struct discovery_issue {
    QString source;
    QString reason;
    discovery_issue_kind kind = discovery_issue_kind::error;
};

enum class discovery_source_kind { windows_registry, start_menu, windows_apps, xdg_user, xdg_system, steam, programs };

// App Paths and shortcuts (or XDG overrides) must be reconciled together. Steam is independent.
enum class discovery_group { applications = 1, games = 2 };
Q_DECLARE_FLAGS(discovery_groups, discovery_group)
Q_DECLARE_OPERATORS_FOR_FLAGS(discovery_groups)

struct discovery_sources {
    bool system = false;
    bool user = false;
    QStringList folders{};
    bool steam = false;

    discovery_groups groups() const {
        discovery_groups result;
        if (system || user || !folders.isEmpty())
            result |= discovery_group::applications;
        if (steam)
            result |= discovery_group::games;
        return result;
    }

    discovery_sources restricted(discovery_groups groups) const {
        const bool applications = groups.testFlag(discovery_group::applications);
        return {applications && system, applications && user, applications ? folders : QStringList{},
                steam && groups.testFlag(discovery_group::games)};
    }

    bool operator==(const discovery_sources &) const = default;
};

struct discovery_inventory {
    QVector<app_record> records;
    QVector<discovery_issue> issues;
    QSet<discovery_source_kind> incomplete_sources;
    QSet<QString> missing_targets{};
    bool unsettled(const app_record &record) const;
};

struct catalog_import_result {
    qsizetype added = 0;
    qsizetype duplicates = 0;
    qsizetype updated = 0;
    qsizetype removed = 0;
    QVector<qint64> added_ids{};
};

enum class import_conflict_policy { skip, replace_metadata };

struct import_match {
    qint64 first_id = 0;
    qsizetype count = 0;
    QHash<QString, qint64> by_profile;

    void add(qint64 id, const QString &profile) {
        if (count == 0)
            first_id = id;
        ++count;
        auto it = by_profile.find(profile);
        if (it == by_profile.end())
            by_profile.insert(profile, id);
        else
            it.value() = 0;
    }

    qint64 replacement_id(const QString &profile) const { return count == 1 ? first_id : by_profile.value(profile); }
};

enum class discovery_phase { running, cancelling, committing };

struct discovery_control {
    std::atomic_bool requested = false;
    std::atomic<discovery_phase> phase = discovery_phase::running;
    bool additions_only = false;
    bool separate_launches = false;
    bool background = false;
    discovery_groups checked = discovery_group::applications | discovery_group::games;
};

class DiscoveryCancelled : public std::runtime_error {
public:
    DiscoveryCancelled() : std::runtime_error("Discovery cancelled") {}
};

struct scenario_step {
    qint64 application_id = 0;
    int delay_ms = 0;
    bool enabled = true;
    QString launch_profile;
    bool operator==(const scenario_step &) const = default;
};

struct launch_profile {
    QString id;
    QString name;
    QString kind;
    QString icon_path;
};

struct scenario_record {
    qint64 id = 0;
    QString name;
    QVector<scenario_step> steps;
};

struct saved_filter {
    qint64 id = 0;
    QString name;
    QString query;
    QString section = "library";
    QString tag;
    int sort_mode = 0;
    Qt::SortOrder sort_order = Qt::AscendingOrder;
    std::optional<file_collection> collection{};
};

struct target_shortcut {
    bool scenario = false;
    qint64 target_id = 0;
    QString sequence;
};

struct catalog_snapshot {
    QVector<app_record> applications;
    QHash<QString, usage_record> file_usage;
    QStringList tags;
    QVector<scenario_record> scenarios;
    QVector<workspace_record> workspaces;
    QVector<saved_filter> filters;
    QVector<target_shortcut> target_shortcuts;
};

struct path_relocation {
    qint64 application_id = 0;
    QString name;
    QString old_path;
    QString new_path;
    QString old_directory;
    QString new_directory;
    QString issue;
    bool uses_existing_configuration = false;
    // An automatic update must still refer to the launch configuration seen during discovery.
    qint64 expected_configuration_id = 0;
    QString old_root{};
    QString new_root{};
    QStringList new_sources{};
    qint64 existing_application_id = 0;
    qint64 merged_application_id = 0;
};

struct inventory_choices {
    QVector<app_record> records;
    QVector<app_record> confirmed_removals;
    QVector<app_record> cleanup_candidates;
    QVector<path_relocation> updates{};
    QVector<app_record> verified_sources{};
};

Q_DECLARE_METATYPE(app_record)
Q_DECLARE_METATYPE(QVector<app_record>)
Q_DECLARE_METATYPE(QVector<discovery_issue>)
Q_DECLARE_METATYPE(scenario_record)
Q_DECLARE_METATYPE(catalog_snapshot)
Q_DECLARE_METATYPE(path_relocation)
Q_DECLARE_METATYPE(QVector<path_relocation>)

#endif
