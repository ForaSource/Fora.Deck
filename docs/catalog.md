# Catalog management

[Documentation index](README.md) · [Search and shortcuts](usage.md) · [Complete backups](profile.md)

## Discovering and adding applications

Discovery finds Windows system apps, registry and Start menu entries, Linux desktop entries, and installed Steam games.
Choose **Library actions** (…) → **Find installed applications** to start discovery.
To add your own application, use **Add** to choose or drop an application file or shortcut. You can also drop it onto the main window.
Review the suggested name, target and launch options, then confirm with **Add**.
The editor accepts EXE, LNK, BAT and CMD on Windows, and desktop entries, AppImages and supported executables on Linux.
Select several application files to review a batch import.
If your selection also contains documents, review the **My files** draft first. Adding or skipping the files continues
to the application review. Cancelling the file draft stops the entire selection.

Discovery and imports open a review window before changes. For discovery, review the application icons, names, and full
paths, then choose **Add selected**. Long paths wrap within the target column.
JSON/file previews also show sources, arguments, and working directories; choose **Import selected** to save those entries.
Cancelling before commit leaves the catalog unchanged. Search and select/clear controls affect visible results,
retaining hidden selections.
Rejected files have a reason.

At normal startup, Fora.Deck checks selected discovery sources in the background. If you are connecting a folder,
searching files or working in another section, the startup review waits until you return to the application list.
The **New applications** window requires **Add selected** to add any new configurations.
Existing ones retain their names, tags, favorites, history, and launch options. After the reviews, discovery commits
location and source updates, selected additions, and checked removals together. When nothing needs confirmation, discovery updates existing records and applies the removal
settings below automatically. Once the commit starts, it cannot be cancelled.
Startup checks do not show manual scan progress or scan-result notifications; actual catalog changes produce a brief count notification.
The `--check-startup` maintenance command uses a temporary profile and does not scan the computer.

## While Fora.Deck is open

Fora.Deck watches the enabled sources in **Settings → Library**. On Windows this includes registered App Paths
and Start menu shortcuts. Linux uses the system and user XDG application directories. Local Steam libraries
are checked when either standard source is enabled. To include a folder of your own shortcuts, use
**Additional shortcut folders → Add folder** and save. Only shortcuts directly in the folder are considered
(`.lnk` on Windows and `.desktop` on Linux). Downloading an installer does not add it to the library.
These folder choices apply only to application discovery and stay local to the profile.

After an installation, open **Review changes** in the notification or choose **Library actions → Review application
changes**. Fora.Deck checks the sources again before showing the list and verifies the selected launches before saving.
Choose **Add** to create a card or **Ignore** to hide that launch configuration from future scans.
For a group, check the entries you want and choose **Add selected** or **Ignore selected**.
Unselected suggestions remain available. **Later** and closing the notification or review keep the list for later.
When a source is temporarily unavailable, its unverified suggestions stay out of the list until they can be checked.
While a Steam game or an application selected for pausing smart search is running, the notification waits until it ends.
**Library actions → Undo removal** remains available during the game, even while the notification is deferred.
The same installation can update multiple sources without creating multiple identical suggestions.

## Exclusions and missing applications

**Hide unchecked applications from future scans after confirming** remembers unchecked launch configurations when you
choose **Add selected**, even with no rows checked. Turn the option off to skip unchecked entries for this scan and let
future manual or startup scans offer them again. Cancelling the review saves neither new applications nor exclusions.
Manually removing an application also excludes other discovered launch modes for the same target.
Undo removes discovery exclusions created by that removal and preserves earlier exclusions.
Use **Settings → Library → Reset discovery exclusions** to make excluded entries eligible again.

**Ask before removing uninstalled applications from the library** is enabled by default in **Settings → Library**.
Removal candidates start unchecked. Review the names and paths, then check entries to enable **Remove selected**.
**Keep all** is the default dialog action. If a scan also shows additions,
it applies the removals after that final review. Disabling the option removes confirmed missing entries automatically.
Each removal candidate shows the specific missing file, or the missing Steam manifest and installation folder /
Linux desktop entry and executable. The reason comes from the same verified-drive checks used to select candidates.

Removal requires evidence from the same local volume where a target was previously available and a fresh check before deletion.
Unavailable or changed volumes, unobserved paths, access errors, broken links, and uncertain shell targets are kept for manual review.
Windows additionally excludes removable and network drives from automatic removal; Linux checks supported local filesystem types.
An incomplete source keeps its own uncertain entries. A shortcut with a known missing target is reported separately.
Steam removal requires both manifest and installation folder to be missing; a missing Linux desktop entry also needs its recorded executable to be missing.
Confirmed uninstall removal supports undo and does not prevent a later reinstall from being discovered.

**Automatically remove unavailable applications without icons** is a separate **Settings → Library** option, enabled by default.
During startup and manual scans it removes unavailable catalog entries whose icon is missing, including stale Windows app entries.
Running applications and entries on unavailable or changed volumes are kept, including Steam games on disconnected
drives. Cleanup rechecks the volume before removing an entry. The removal supports undo and allows later rediscovery.
On Windows, Fora.Deck also checks for [application updates that changed the executable path](profile.md#moved-applications)
before cleanup. A recognized update keeps the existing card and its workspace links.

## Duplicates and scan reports

Open **Library actions → Library health** (also available in **Settings → Library**) for a current overview
of unavailable applications, entries on unavailable drives, pending removal candidates and launch failures
recorded during this session. A successful launch clears that application's failure. The dialog also shows
the last operation error in this session, per-source file index diagnostics and the last discovery report.
Use **Refresh availability**, **Locate application…**, **Recover moved folder…** or **Refresh file index**
from the overview. Automatic cleanup runs during application scans.

Open **Last scan details** in the library or **Settings → Library** to read or copy the most recent report.
It separates additions, duplicates, skipped entries, and errors.

Duplicate detection compares launch configurations, not just names. The same executable with different arguments or effective working directories
can have separate entries; manual addition rejects an existing configuration. Symbolic links share a canonical target while retaining invocation paths.
An omitted Windows working directory and the executable's folder are equivalent. A shortcut incorrectly using its EXE as its working directory
is normalized to that folder.

When opening the library or applying path recovery, cards with the same launch configuration and default browser profile
are consolidated. The oldest compatible card keeps its ID. Alternate names, aliases, tags, favorites, launch history and
discovery sources are retained. Workspaces and [older launch scenarios](profile.md#upgrading-launch-scenarios)
now reference the remaining card. A shortcut is transferred
when only one of the cards has one. Two separate shortcuts or metadata that exceeds catalog limits keep the cards separate.

Discovery prefers a matching Start menu shortcut over an App Paths record, preserving shortcut arguments.
Distinct launch arguments and working directories appear separately in the desktop review.
Discovery can also consolidate equivalent same-name cards, preserves user metadata, and never
launches imported apps.
Cancellation before transaction commit rolls back additions; cancellation is unavailable once commit starts.

## Steam games

Steam discovery reads local `libraryfolders.vdf`, `appmanifest_*.acf`, and cached `appinfo.vdf` metadata across local libraries.
Game cards can show executable paths and cached icons, but games launch through `steam://run/<appid>`.
Moving a game and rescanning preserves its card ID, tags, and favorites. Rescan to enrich older cards.

If executable metadata is missing or unsupported, the installation folder is shown without guessing between executable files.
Steam files are not changed; no Web API or login is required.

## JSON import and export

Use JSON to transfer application cards. Format 1 includes names, typed launch targets, arguments, working directories,
browser defaults, search aliases, favorites, and assigned tags. Executable targets use absolute paths; URI, AUMID, and Steam targets use validated identifiers.
Windows file targets use `.exe`, `.bat`, and `.cmd`. An absolute path to a supported target can be imported
when its file is unavailable on the current machine. Linux executable paths do not need a filename extension.

Import validates the whole file before writing. Invalid input reports a record, field, and reason and leaves the catalog unchanged.
Limits are 32 MiB and 50,000 applications. Optional fields can be omitted; supplied fields must have their expected JSON types.

Conflicts are skipped by default without changing the existing card or its launch metadata. Explicit replacement changes
the matching card's name, aliases, tags, favorite, and default launch profile while retaining its ID, discovered location,
history, and links. For repeated configurations within one file, the first selected entry wins with skip and the last wins
with replacement.

JSON does not transfer the complete profile. Use a [`.foradeckprofile` backup](profile.md) for settings, workspaces, global hotkeys,
unused tags, saved filter records, saved file paths, and usage history.

## Bulk editing and removal

Use Ctrl/Shift to select several library entries in the list or cards. With two or more selected entries,
the footer shows the count and actions for tags, removal and clearing the selection.
Open **Tags** from the footer or the application's context menu. Check tags to assign them, uncheck tags to remove them,
or enter new tags separated by commas. A dash marks a tag assigned to only some of the selected applications.
Leave the dash in place to keep those assignments. Choose **Save** to apply changes.
Use the **Favorites** submenu to add or remove all selected applications from favorites.

Removal confirms the entry count and deletes catalog entries only. **Undo removal** restores the last deletion in the
current session, including metadata and unchanged workspace links. Undo is available from
**Library actions** after the notification disappears, and directly from the notification banner while it is visible.
In profiles with older launch scenarios, Undo also restores the removed steps. It refuses to overwrite
conflicting new entries or linked scenarios that have changed since removal.
