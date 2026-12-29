#!/usr/bin/env python3
"""Seed and verify the profiles used by the Windows installer upgrade check."""

import argparse
from contextlib import closing
from pathlib import Path
import sqlite3
import sys


def read_only(path):
    return sqlite3.connect(path.resolve().as_uri() + "?mode=ro", uri=True, timeout=1)


def seed_legacy(database, command, working_directory):
    # Match the original base and desktop migrations, including their catalog indexes.
    schema = """
        PRAGMA foreign_keys=ON;
        CREATE TABLE applications(id INTEGER PRIMARY KEY AUTOINCREMENT,name TEXT NOT NULL,path TEXT);
        CREATE TABLE tags(id INTEGER PRIMARY KEY AUTOINCREMENT,name TEXT NOT NULL UNIQUE);
        CREATE TABLE application_tags(
            application_id INTEGER NOT NULL REFERENCES applications(id) ON DELETE CASCADE,
            tag_id INTEGER NOT NULL REFERENCES tags(id) ON DELETE CASCADE,PRIMARY KEY(application_id,tag_id));
        CREATE INDEX application_tags_tag_id ON application_tags(tag_id);
        CREATE INDEX desktop_applications_name ON applications(name);
        CREATE INDEX desktop_applications_path ON applications(path);
        CREATE TABLE desktop_application(
            application_id INTEGER PRIMARY KEY REFERENCES applications(id) ON DELETE CASCADE,
            arguments TEXT NOT NULL DEFAULT '',working_directory TEXT NOT NULL DEFAULT '',
            favorite INTEGER NOT NULL DEFAULT 0,last_launch INTEGER NOT NULL DEFAULT 0);
        CREATE TABLE desktop_scenario(id INTEGER PRIMARY KEY AUTOINCREMENT,name TEXT NOT NULL);
        CREATE TABLE desktop_scenario_step(
            scenario_id INTEGER NOT NULL REFERENCES desktop_scenario(id) ON DELETE CASCADE,
            position INTEGER NOT NULL,application_id INTEGER NOT NULL REFERENCES applications(id) ON DELETE CASCADE,
            delay_ms INTEGER NOT NULL CHECK(delay_ms BETWEEN 0 AND 3600000),enabled INTEGER NOT NULL,
            PRIMARY KEY(scenario_id,position));
    """
    with closing(sqlite3.connect(database)) as connection, connection:
        connection.executescript(schema)
        connection.execute("INSERT INTO applications VALUES (42, 'Legacy catalog entry', ?)", (command.as_posix(),))
        connection.execute("INSERT INTO tags VALUES (43, 'Legacy tag')")
        connection.execute("INSERT INTO application_tags VALUES (42, 43)")
        connection.execute("INSERT INTO desktop_application VALUES (42, ?, ?, 1, 0)",
                           ("/d /c exit 0", working_directory.as_posix()))
        connection.execute("INSERT INTO desktop_scenario VALUES (55, 'Legacy scenario')")
        connection.execute("INSERT INTO desktop_scenario_step VALUES (55, 0, 42, 0, 1)")


def seed_release(database, migrated_catalog, version):
    # Reuse the application's migrated catalog and omit schema changes newer than the baseline release.
    if version not in (9, 10, 12):
        raise ValueError(f"Unsupported fixture version: {version}")
    with closing(read_only(migrated_catalog)) as source, closing(sqlite3.connect(database)) as connection, connection:
        source.backup(connection)
        connection.execute("PRAGMA foreign_keys=ON")
        connection.execute("BEGIN")
        # Undo the v15 scenario conversion, including its resources, before seeding older workspaces.
        connection.execute("DELETE FROM workspace")
        connection.execute("DROP TABLE file_collection")
        connection.execute("DROP TABLE workspace_condition")
        if version < 12:
            connection.execute("DROP TABLE profile_state")
            connection.execute("DROP TABLE workspace_browser_set")
        if version == 9:
            connection.execute("DROP TABLE workspace_window")
            connection.execute("DROP TABLE workspace_item")
            connection.execute("DROP TABLE workspace")
        else:
            connection.execute("INSERT INTO workspace VALUES (66, 'Legacy workspace', 'legacy workspace', 1, 1)")
            connection.execute(
                "INSERT INTO workspace_item VALUES (67, 66, 0, 0, 42, '', 'Legacy app resource', '', 1, 0)")
            connection.execute("INSERT INTO workspace_window VALUES (67, 'legacy-monitor', 0.125, 0.25, 0.5, 0.5, 0)")
        connection.execute(f"PRAGMA user_version={version}")


def verify(database, expected_version, command, working_directory, workspace):
    with closing(read_only(database)) as connection:
        def expect(label, sql, expected):
            actual = connection.execute(sql).fetchall()
            if actual != expected:
                raise ValueError(f"{label}: expected {expected!r}, got {actual!r}")

        schema = connection.execute("PRAGMA user_version").fetchone()[0]
        if schema < expected_version:
            raise ValueError(f"Old profile schema {schema}; expected {expected_version}")
        if schema != expected_version:
            raise ValueError(f"Unexpected profile schema {schema}; expected {expected_version}")
        expect("SQLite integrity", "PRAGMA integrity_check", [("ok",)])
        expect("Foreign keys", "PRAGMA foreign_key_check", [])
        expect("Application, launch target and tag", """
            SELECT a.id, a.name, t.kind, d.favorite, g.id, g.name
            FROM applications a JOIN desktop_application d ON d.application_id = a.id
            JOIN launch_configuration c ON c.id = a.configuration_id
            JOIN launch_target t ON t.id = c.target_id
            JOIN application_tags l ON l.application_id = a.id
            JOIN tags g ON g.id = l.tag_id WHERE a.id = 42
        """, [(42, "Legacy catalog entry", "executable", 1, 43, "Legacy tag")])
        target = connection.execute("""
            SELECT c.path, c.arguments, c.working_directory
            FROM applications a JOIN launch_configuration c ON c.id = a.configuration_id WHERE a.id = 42
        """).fetchone()
        if (Path(target[0]), target[1], Path(target[2])) != (command, "/d /c exit 0", working_directory):
            raise ValueError(f"The launch path, arguments or working directory changed: {target!r}")
        expect("Scenario and application step", """
            SELECT s.id, s.name, p.position, p.application_id, p.delay_ms, p.enabled
            FROM desktop_scenario s JOIN desktop_scenario_step p ON p.scenario_id = s.id WHERE s.id = 55
        """, [(55, "Legacy scenario", 0, 42, 0, 1)])
        # A second conversion gets a suffixed name, so verify the entire workspace list.
        expect("Workspace names", "SELECT name FROM workspace ORDER BY name",
               [("Legacy scenario",)] + ([("Legacy workspace",)] if workspace else []))
        expect("Converted scenario and application resource", """
            SELECT w.name_key, i.position, i.kind, i.application_id, i.target, i.display_name,
                   i.launch_profile, i.enabled, i.reuse_existing
            FROM workspace w JOIN workspace_item i ON i.workspace_id = w.id WHERE w.name = 'Legacy scenario'
        """, [("legacy scenario", 0, 0, 42, "", "Legacy catalog entry", "", 1, 1)])
        expect("Workspace, application resource and placement", """
            SELECT w.id, w.name, i.id, i.position, i.kind, i.application_id, i.display_name,
                   i.enabled, i.reuse_existing, p.monitor_id, p.x, p.y, p.width, p.height, p.maximized
            FROM workspace w JOIN workspace_item i ON i.workspace_id = w.id
            JOIN workspace_window p ON p.item_id = i.id WHERE w.id = 66
        """, [(66, "Legacy workspace", 67, 0, 0, 42, "Legacy app resource", 1, 0,
               "legacy-monitor", 0.125, 0.25, 0.5, 0.5, 0)] if workspace else [])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="action", required=True)
    legacy = commands.add_parser("seed-legacy")
    legacy.add_argument("database", type=Path)
    legacy.add_argument("command", type=Path)
    legacy.add_argument("working_directory", type=Path)
    release = commands.add_parser("seed-release")
    release.add_argument("database", type=Path)
    release.add_argument("migrated_catalog", type=Path)
    release.add_argument("version", type=int, choices=(9, 10, 12))
    commands.add_parser("schema").add_argument("database", type=Path)
    check = commands.add_parser("verify")
    check.add_argument("database", type=Path)
    check.add_argument("expected_version", type=int)
    check.add_argument("command", type=Path)
    check.add_argument("working_directory", type=Path)
    check.add_argument("--workspace", action="store_true")
    options = parser.parse_args()
    try:
        if options.action == "seed-legacy":
            seed_legacy(options.database, options.command, options.working_directory)
        elif options.action == "seed-release":
            seed_release(options.database, options.migrated_catalog, options.version)
        elif options.action == "schema":
            with closing(read_only(options.database)) as connection:
                print(connection.execute("PRAGMA user_version").fetchone()[0])
        else:
            verify(options.database, options.expected_version, options.command, options.working_directory,
                   options.workspace)
    except (OSError, sqlite3.Error, ValueError) as error:
        print(f"{options.database}: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
