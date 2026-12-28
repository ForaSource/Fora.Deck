#ifndef FORADECK_PROFILE_SCHEMA_H
#define FORADECK_PROFILE_SCHEMA_H

#include <filesystem>
#include <sqlite3.h>

namespace foradeck {
inline constexpr int profile_schema_version = 15;
int read_schema_version(sqlite3 *connection);
void validate_profile(sqlite3 *connection);
void prune_unused_launch_data(sqlite3 *connection);
void backup_database(sqlite3 *connection, const std::filesystem::path &destination);
void migrate_profile(sqlite3 *connection, const std::filesystem::path &path);
}

#endif
