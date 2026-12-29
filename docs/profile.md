# Profiles and recovery

[Documentation index](README.md) · [Catalog transfer](catalog.md#json-import-and-export) · [Plugin safe mode](plugins.md#safe-mode)

## Storage modes

**Settings → Profile** shows the actual database and settings paths, schema/product versions, storage mode, and last error.
Use these displayed paths when locating your profile; operating-system configuration can change the defaults.

| Mode | Storage |
| --- | --- |
| Installed | The operating system's per-user data folders. The catalog is normally `%LOCALAPPDATA%\Fora.Deck\foradeck.db` on Windows or `${XDG_DATA_HOME:-~/.local/share}/Fora.Deck/foradeck.db` on Linux. |
| Portable folder | A `portable.flag` beside the executable selects its adjacent `data/` directory. Keep that directory during upgrades. |
| AppImage | A normally launched AppImage uses `<AppImage filename>.data` beside the image. Keep the corresponding directory when replacing or renaming the image. |

The file index is a separate, rebuildable `file-index.sqlite` cache. Saved file paths, file favorites/tags and usage history are durable profile data;
the index is not a copy of the documents themselves.

[Smart search](usage.md#smart-search) stores its model under `smart-search/` and its index in
`content-index.sqlite` next to the name index. Both start in the profile. You can
[move the two indexes together](file-search.md#move-the-search-indexes) in **Settings → Local data**.
The location record is local to this profile and is excluded from profile backups. Each indexed photo or sampled video frame uses
3 KiB of vector data plus database overhead. The database also contains readable document text,
optional screenshot text, speech transcripts, timing data and in-progress video checkpoints.
Copying an entire portable folder also copies any indexes still stored there. Clear the content index and remove the model in
**Settings → Smart search** before sharing a portable copy. Review the search scope after moving a profile.
Saving Basic or Full file search binds the content permission to the current computer and profile
location. If you copy a portable data directory to another location, filename indexing can keep running.
Review content access under **Settings → Smart search** before enabling it in the new location.
An older settings file without a recorded binding may still use the original defaults.
The single-folder setup asks separately about reading documents and images. A local folder
restriction stays restricted if a folder or volume disappears.
At startup the app checks cached links and reuses matching file versions, including document text and image vectors.

On the first launch after upgrading from an installed XLibrary build, Fora.Deck copies the previous catalog and settings to the new profile directory.
For portable copies it creates `foradeck.db` in the existing `data/` directory. Close the previous build before migrating.
The previous catalog stays available as a safety copy. If you rename or replace an AppImage, move its adjacent profile directory to match the new filename before launching it.

## Upgrading launch scenarios

When you first open a profile from before schema 15, Fora.Deck copies compatible launch scenarios
into [Workspaces](usage.md#workspaces). Restoring a backup from an earlier schema applies the same
upgrade. Existing workspaces keep their names. If you already have a workspace called `Design`,
the copy becomes `Design (2)`, then `Design (3)` if necessary.

A scenario must contain 1–32 steps. Every step, including a disabled one, must have zero delay
and refer to a library application. The name and launch profiles must also be valid for a workspace.
Fora.Deck copies the full list in order, preserving repeated apps, launch profiles and disabled steps.
If a scenario does not qualify, the original stays in the profile and no workspace is created.

Existing integrations, assigned shortcuts and `foradeck --scenario-id ID` still use the original
scenario, including any delays. During such a run, **Workspaces → Cancel run** stops the remaining
steps and leaves open applications running.

To run a copy, select it in **Workspaces** or type `@` in quick search. Editing or deleting
the copy leaves the original unchanged. Restarting never recreates a deleted copy.
Copied applications can reuse a verified window. Review **Launch and window options**
if a repeated entry should request a new window.

Versions that support only older schemas cannot open the upgraded database. Keep a
[pre-upgrade backup](#complete-backups) if you plan to use an older version again.

## Complete backups

Choose **Settings → Profile → Back up profile…** to create a `.foradeckprofile` file.
The backup includes application cards and launch configurations, aliases, all tags, original scenario records,
workspaces with resource order and placement, settings, hotkey assignments,
saved filter records (including smart-folder rules and path exclusions), saved file paths and file favorites/tags,
discovery sources, launch/file usage history,
and whether you have dismissed the [quick tour](usage.md#first-launch).
This transfers more than the [JSON catalog format](catalog.md#json-import-and-export).

Backups contain private paths and arguments. To transfer the actual documents, create and check a
[separate folder backup](archives.md#make-a-portable-backup-or-transfer) under **My files → Backup and restore**.
Native plugin binaries, local [theme background copies](plugins.md#personal-backgrounds)
and OS-stored credentials are excluded. [Recorded actions](automation.md) include their chosen labels,
selectors and dependent resources. Treat these details as private. [AI](assistant.md) settings, approvals,
activity, provider keys, monitoring samples and permission to run at sign-in stay outside the backup.
Smart search folder approvals, pause state, downloaded weights and the derived content index are also excluded.
Saved comparison folders and their history, cleanup protections, storage measurements, optional process observations and
manual report-year corrections stay local. The temporary attachment set is never saved in the catalog.
After restoring a backup, file search starts off. Review the saved file search paths before enabling indexing again.
Set up important folders and exclusions again before reviewing cleanup on the destination computer.
See [updating portable copies](updates.md#upgrading-to-100) before replacing a ZIP or AppImage.

## Restoring a profile

1. Choose **Settings → Profile → Restore profile…** and select the backup. You can also select a backup from an older version.
2. Review the preview. Fora.Deck checks the format, schema, date, contents, and file fingerprint before replacement.
3. Confirm restoration and restart Fora.Deck when prompted to apply all settings.

Restoration replaces the current profile. Fora.Deck preserves its previous database, journals, settings, and a complete backup when readable.
An interrupted replacement rolls back at the next startup. Keep your own separate backups as well.
After a restore or a settings reset, review AI permissions and login automation again. The system credential
store keeps existing keys under the original local profile path. Moving a portable profile to another path
requires setting up credentials there. Delete unneeded keys from the original profile before moving it.

Schema upgrades are sequential and transactional. Before migration, an existing database receives a timestamped
`.before-schema-v<target>.*.bak` snapshot. A database from an unsupported newer schema is refused without changing it.
The schema number is independent of the product version; see **Settings → Profile** for the current values.

## Moved applications

On Windows, when an update removes a saved EXE, Fora.Deck can repair the existing card automatically.
Workspaces, launch scenarios and keyboard shortcuts keep using that card. Its name, arguments, tags,
favorites and history stay intact. A working directory inside the old version follows the update.

- For apps installed under `WindowsApps`, Fora.Deck checks the [packages registered for the current user](https://learn.microsoft.com/en-us/windows/win32/api/appmodel/nf-appmodel-getpackagesbypackagefamily)
  when the library opens, during background availability checks and on **Refresh availability**.
  It looks for the same executable within a single replacement package of the same family. A renamed
  main executable must also match the package manifest, product name and original subfolder.
- For other EXEs, **Find installed applications** and startup scans can recognize a single newer
  version under the same installation folder, such as `Editor/app-1.9.0/bin/Editor.exe` moving to
  `Editor/app-1.10.0/bin/Editor.exe`. The change is saved with the rest of the scan.

If several replacements match, Fora.Deck leaves the old card in place for review. After a launch
path changes, review any [Run at login](automation.md#run-at-login) approval for that workspace.

Use **Locate application…** in an unavailable application's details to select its replacement.
For a directory move, use **Settings → Profile → Recover moved folder…** to preview candidate replacements and apply selected valid entries together.
Fora.Deck keeps tags, favorites, history, arguments and links to the application. If recovery produces duplicate cards,
see [how Fora.Deck handles their links](catalog.md#duplicates-and-scan-reports).

## Diagnostics and reset

The profile page can export diagnostics for a bug report. The export omits catalog contents, arguments, settings values, tokens, and raw errors,
but includes local profile paths. Inspect the file before sharing it if those paths are private.

The confirmed preference reset in settings retains the catalog, saved file paths and file favorites/tags. Restart afterwards.
**Settings → Library → Clear usage history** separately clears application/file usage counts and recent launch history.

If a plugin prevents normal startup, use [safe mode](plugins.md#safe-mode) to disable it.
Plugin packages and the local approvals for API v1 are outside complete profile backups.
Resetting preferences or restoring a profile keeps local installation records but clears plugin activation and permissions.
If the authorization file cannot be updated, plugins stay disabled. Restore write access to the profile and
restart Fora.Deck to retry the cleanup before enabling plugins again.
