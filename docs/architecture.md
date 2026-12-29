# Architecture

Fora.Deck is a C++23 desktop application built with Qt Widgets and SQLite. It has
two primary application targets: `foradeck_core` for the backend and `foradeck` for the desktop
application. The backend uses Qt Core, Gui and Concurrent; on Linux it also uses
Qt DBus. It does not depend on widgets or headers in `desktop/`.

The product and Qt translation context are named Fora.Deck. The executable, CMake project and
technical Qt application name are `foradeck`. Linux uses the desktop ID `io.github.ForaSource.ForaDeck`.
Startup resolves the installed profile directory from the same platform path as the catalog database.

## Component ownership

| Component | Responsibility |
| --- | --- |
| [`main.cpp`](../main.cpp) | Application startup, profile selection, profile lock, single-instance IPC and command dispatch. |
| [`Manager`](../src/Manager.h) | Catalog operations and worker lifecycle, discovery review, launch coordination, availability and process polling. |
| [`Database`](../src/Database.h) | SQLite connection, catalog reads/writes, transactions, metadata, removal undo and path relocation. |
| [`Application`](../src/Application.h) | Target resolution, discovery, launch identities, launch modes and platform-specific application behavior. |
| [`Heartbeat`](../src/Heartbeat.h), [`WindowManager`](../src/WindowManager.h) | Process identity/monitoring and native window operations. |
| [`FileManager`](../src/FileManager.h) | File indexing and queries, saved files, file favorites/tags and asynchronous file work. |
| [`FileWatch`](../src/FileWatch.h), [`FileCollection`](../src/FileCollection.h) | Bounded local change detection and predicates for saved file searches. |
| [`DocumentReview`](../src/DocumentReview.h), [`PhotoAlbums`](../src/PhotoAlbums.h) | Local document evidence, reporting periods, related references, date sources and album candidates. |
| [`Archive`](../src/Archive.h), [`ArchiveStorage`](../src/ArchiveStorage.h) | Folder comparison, drive identity, checked writes, portable manifests, verification and recovery. |
| [`StorageSurvey`](../src/StorageSurvey.h), [`StorageCleanup`](../src/StorageCleanup.h) | Allocation measurements, opt-in history, protected paths and confirmed recycling. |
| [`ActivityHistory`](../src/ActivityHistory.h) | Optional local process observations with exclusions and coverage gaps. |
| [`AttachmentSet`](../desktop/attachments.h), [`AttachmentExport`](../src/AttachmentExport.h) | Session selection, private clipboard PNGs and verified exports. |
| [`ProfileSchema`](../src/ProfileSchema.h), [`ProfileBackup`](../src/ProfileBackup.h), [`ProfileSettings`](../src/ProfileSettings.h) | Schema validation/migration and profile backup, recovery and settings handling. |
| [`SearchQuery`](../src/SearchQuery.h), [`LaunchIdentity`](../src/LaunchIdentity.h), [`LaunchArguments`](../src/LaunchArguments.h) | Shared search matching and launch identity/argument rules. |
| [`DesktopService`](../desktop/DesktopService.h) | Qt-facing coordination, operation state, settings, selection, scenarios and signals consumed by the UI. |
| [`WorkspaceCoordinator`](../desktop/WorkspaceCoordinator.h) | Preflight, serial execution, readiness checks and cancellation. A dedicated executor queries the native window backend and verifies placement. |
| [Recording and playback](../desktop/workspace_automation.h) | Workspace dependencies, explicit local consent, session startup and access to [native controls](../desktop/workspace_action.h). |
| [`SystemMonitor`](../desktop/system_monitor.h) | Presents whole-system samples from Heartbeat, handles time-limited history and verifies window targets. |
| [`AiService`](../desktop/ai_service.h) | Routes connected requests through the [tool registry](../src/AssistantTools.cpp), desktop operations and existing catalog transactions. |
| [`AiCloud`](../desktop/ai_cloud.h) | Checks request scope and quota, uses OS-backed provider credentials and handles bounded [provider responses](../src/CloudModels.cpp). |
| [`LibraryModel`](../desktop/LibraryModel.h) | Application model, filtered/sorted views and the shared asynchronous application/file icon cache. |
| [`MainWindow`](../desktop/MainWindow.h), [`LibraryViews`](../desktop/LibraryViews.h), [`SettingsView`](../desktop/SettingsView.h), [`editors`](../desktop/editors.h) | Windows, navigation, library views, settings and editing forms. |
| [`SearchResults`](../desktop/SearchResults.h), [`SearchOverlay`](../desktop/SearchOverlay.h), [`SearchTools`](../desktop/SearchTools.h) | Search presentation shared by the library and compact launcher. |
| [`PlatformIntegration`](../desktop/PlatformIntegration.h) | Desktop integration, including global shortcuts and appearance-related platform behavior. |
| [`UpdateChecker`](../desktop/UpdateChecker.h), [`GithubTokenStore`](../desktop/GithubTokenStore.h) | Release queries/downloads and OS-backed credential storage. |

Platform-specific backend code lives in `src/Windows/` and `src/Linux/`.
`desktop/WindowsIntegration.cpp` and `desktop/LinuxIntegration.cpp` provide the
corresponding desktop integration. New backend behavior belongs with its existing
owner rather than in a second desktop-only catalog or process implementation.

## Threading and operation flow

`DesktopService` creates a `Manager` and moves it to a dedicated `QThread`.
Catalog operations are queued to that worker; results and catalog snapshots return
through Qt signals. `Manager` owns the `Database`. Widgets consume the desktop
service and models rather than opening a competing catalog connection.

Discovery and launch-profile work use separate thread pools. `FileManager` owns
its scan and query pools. Request IDs and generation/cancellation tokens allow
consumers to discard stale work. These mechanisms are part of the operation
contract: closing a preview, changing a query or cancelling a scenario must not
apply an old result to the new state.

Discovery and JSON import prepare records for review before catalog writes.
`Database::import_records` owns the transaction and conflict policy. A confirmed inventory
applies observed location updates, additions, and revalidated removals in the same transaction. Cancellation
is checked before commit; once commit begins, cancellation is no longer accepted.
Startup inventory checks reuse discovery and the same review/write path, with
quieter presentation than a manual scan.
[DiscoveryWatch](../src/DiscoveryWatch.h) observes active application sources on a separate event loop.
It coalesces changes and signals the desktop to reconcile the affected source group using the discovery pool.
The profile keeps fingerprints of pending choices. Reopening a suggestion reads the current source,
and confirming it checks the selected launch data again before import.

Scenario scheduling and per-step state live in `DesktopService`. Validation and
launching reuse `Manager` and `Application`, including launch profiles and native
target behavior. Steam executable metadata helps display and monitor a game;
launching remains a Steam operation.

## Profiles and persistence

Profile selection happens before the desktop service starts. Each profile has an
instance lock and an IPC identity derived from its canonical path. A second
invocation waits for the existing instance to acknowledge queuing its command.
The acknowledgement means the command was accepted, while its launch result is
reported by the running instance. Restart keeps background and safe mode and
does not replay one-time launch, scenario, or quick search commands.
`--check-startup` uses a temporary profile.

SQLite stores catalog data; INI settings store preferences. Schema handling and
profile backup/restore are separate from application-only JSON import/export.
JSON is useful for exchanging catalog entries, while a full profile backup
preserves a broader set of data. Credentials use the OS credential store and are
not part of a portable profile backup. See [profiles and recovery](profile.md)
for storage locations and backup operations, and [verification](testing.md#startup-checks)
for startup checks.

The file index is managed by `FileManager` separately from the application
catalog. It owns traversal scope, exclusions, cached rows and completed-scan
timestamps and first-indexed file dates, with separate scan and query workers. Scan progress updates status
without republishing the visible query. Saved-file state and file favorites/tags are synchronized with profile settings
through `DesktopService`; queries receive metadata snapshots and apply tag/favorite filters before limiting results. Shared types and
limits live in [`CatalogTypes.h`](../src/CatalogTypes.h) and
[`OperationTypes.h`](../src/OperationTypes.h).

For [smart search](usage.md#smart-search), `FileManager` takes the roots, depths and volume identities
from the active file index or restricts content analysis to a smaller local selection.
On restart it checks cached paths in a background worker. [ContentIndex](../src/ContentIndex.cpp) stores versioned, normalized
visual vectors and a local SQLite FTS5 index of document text in a separate database. It joins those
records to the current file index at query time. Document extraction and visual indexing run outside
the filename and text-query queues. PDFium reads local PDF bytes, miniz reads selected Office and EPUB
parts in memory, and an optional FFmpeg process supplies sampled frames and timestamps.
[ContentOcr](../src/ContentOcr.cpp) reads bounded local images. [ContentSpeech](../src/ContentSpeech.cpp)
feeds overlapping audio blocks to an external local recognizer. These opt-in sources use the same
FTS index as documents and can be removed without recomputing image vectors.
[ContentModels](../src/ContentModels.cpp) checks pinned downloads and [ContentWorker](../src/ContentWorker.cpp)
loads the CPU runtime on demand. [ModelCatalog](../src/ModelCatalog.cpp) lists immutable artifacts
with their revision, size, format and digest. Downloads use HTTPS, verified redirect destinations,
bounded reads and exact byte ranges. Continuation within a transfer requires a stable strong ETag.
Completed files in staging are verified again on retry. A single atomic selection record points
to the validated package. A barrier on the serial content and query queues releases active sessions
before replacement or removal. External Whisper paths are kept separate from managed packages.
The desktop requests visual results explicitly. Other callers of
`FileManager::search` retain name-only behavior by default.

[ProcessingBudget](../src/ProcessingBudget.h) regulates CPU workers, packet sizes and breaks
between committed work units. Permission, pause, quota and source checks stay with the index owner.
The three-second activity timer requests [aggregate readings](../src/ProcessingSensors.cpp) on
the existing system monitor pool. A fresh sample can supply totals and the application's own
process counters. Otherwise the worker requests only those counters and the active child PIDs.
The controller keeps no process names or activity history. A changed PID set, a gap in observations
or an unavailable sensor suppresses acceleration until reliable readings return. The interactive
search queue stays outside the background budget.

[File watching](file-search.md#how-updates-work) supplements scheduled scans for selected folders.
Changes are checked against the active scope and volume before publication. A file revision travels
with the result so [previews](../desktop/search_preview.cpp), copying and drag operations can recheck
the current object. In quick search the synchronous application selection remains usable while
the file query runs. A query generation prevents obsolete completions from replacing newer results.

Smart folders use the existing saved-filter records. A dependent `file_collection` row holds validated
options, including excluded paths. The index applies those restrictions before the result limit.
Loading a rule never expands search access. Content grants, observations, storage measurements and
archive settings stay outside [profile backups](profile.md#complete-backups).

File search, process history, disk measurement and archive operations have independent access controls.
[Portable folder backups](archives.md#make-a-portable-backup-or-transfer) use a description beside ordinary files.
The description carries relative paths and checksums so verification and recovery work without a catalog.
A saved comparison or matched file name alone cannot authorize an overwrite, cleanup or verification result.

## Optional Windows metadata service

The user process owns the search and measurement scopes. Only explicit controls in
the desktop can request service management. [Packaging](releasing.md#optional-windows-service-package)
keeps the machine-wide image separate from the per-user client. An unavailable service,
incompatible protocol or failed trust check leaves the ordinary scanner in place.

The service accepts one bounded request per local connection. The client matches the
server process to SCM and checks the pipe owner. The service uses
[explicit pipe access rights](https://learn.microsoft.com/en-us/windows/win32/ipc/named-pipe-security-and-access-rights)
and identifies the caller through [Windows impersonation](https://learn.microsoft.com/en-us/windows/win32/api/namedpipeapi/nf-namedpipeapi-impersonatenamedpipeclient).
Closing the connection cancels the request. No profile database, plugin code or
content decoder is loaded into the service.

[`VolumeIndex`](../src/VolumeIndex.h) requests one local NTFS root at a time. Name search
and disk measurement have independent limits and checkpoints. A drive-wide recursive pass
uses [MFT enumeration](https://learn.microsoft.com/en-us/windows/win32/api/winioctl/ni-winioctl-fsctl_enum_usn_data)
for directory relationships. For a selected subfolder the service enumerates only that subtree.
Live directory listings under the caller’s token confirm the names, including hard links.
Reparse points are never traversed. A skipped directory contributes a gap to its accessible
parent without exposing the restricted path. Measurements request allocation and link counts
separately. Sparse, compressed or uncertain files require a local `inspect_space` check.

### One-time measurements

The optional `measure` operation in protocol v2 accepts a fresh recursive space request only.
The [NTFS reader](../src/Windows/NtfsListing.cpp) is shared by the service and the local
fallback. It runs with the caller's directory access throughout and opens no raw volume handle.
It keeps the active ancestor handles, checks directory IDs and paths and rechecks access if
an ancestor changes. A [directory listing](https://learn.microsoft.com/en-us/windows/win32/api/winbase/ns-winbase-file_id_extd_dir_info)
supplies lengths and ordinary allocations without opening each file. The client verifies
the selected root and refines sparse, compressed or uncertain entries. Cleanup requires a
fresh matching file revision and a single hard link before accepting any listing-only candidate.

Multiple records share a bounded packet. A matching terminal record must confirm the directory
and file counts. This result carries no cursor. Journal updates, incomplete transfers and
responses from other generations cannot complete a one-time measurement.

### Journal snapshots and updates

The service records the [journal identity](https://learn.microsoft.com/en-us/windows/win32/fileio/using-the-change-journal-identifier)
and start position before enumeration. It reads a bounded range of
[change records](https://learn.microsoft.com/en-us/windows/win32/api/winioctl/ni-winioctl-fsctl_read_usn_journal)
and replaces affected listings through a fixed end position. The initial result already includes
those replacements. A subsequent request returns the accessible parent directories that need
rechecking. For a write to a hard-linked file, the provider also checks the parents of its
[other names](https://learn.microsoft.com/en-us/windows/win32/api/fileapi/nf-fileapi-findfirstfilenamew).
Changes to the link set itself can leave the old parent unknown and require a fresh listing.
The consumer advances its cursor only after applying that range. Replaying a range
after a crash rechecks current metadata instead of applying byte deltas twice.

The cursor binds the user, volume, root identity, creation time, operation and journal.
The client also checks the profile and folder-selection fingerprint. A request generation
only identifies replies to the active subscription and can change on restart. A missing or
truncated journal, a replacement volume, an incomplete rename or an unsupported record invalidates
incremental coverage. The service never creates or reconfigures the system journal.

The transport allows up to one million files and 250,000 subdirectories per snapshot.
The client also budgets 256 MiB for decoded entries. Long names, high directory counts,
the 320 MiB connection budget or a timeout can require an ordinary scan before reaching
the entry limits. For a whole-drive [measurement](storage.md#follow-a-measurement), the desktop
process lists the root and requests separate subtrees. Each subtree is verified before it joins
the measurement. The combined result does not advance a volume-wide journal cursor. The bounded
preview has no cleanup or history authority. [Survey limits](storage.md#read-the-breakdown) apply
to the combined tree independently of the transport.

## UI extension boundary

The [plugin SDK](../sdk/foradeck/plugin_v1.h) exposes catalog collections and a
declarative UI. JavaScript runs in a separate platform sandbox. Fora.Deck owns
catalog validation, permissions, confirmation dialogs, persistence and widget creation.
Plugin permissions and approved package digests belong to the local profile.
[PluginMarket](../src/PluginMarket.cpp) reads the GitHub registry on demand. It checks Git blob IDs and stages
downloads outside the discovery directory. [PluginManager](../desktop/PluginManager.cpp) records market provenance
separately from execution approval and refreshes the normal package list after installation or removal.
[PluginApi](../src/PluginApi.cpp) validates declarative UI changes for both the application and the
[local MCP server](plugins.md#local-mcp-server). The `--mcp` path runs with Qt Core before desktop initialization,
serving fixed embedded resources and processing JSON descriptors over stdio. Only the additional
`--connect` option requests a user-approved link to a running instance. The instance owns the profile,
authorization, request receipts and effect checks. See [AI and MCP](assistant.md) for the trust boundary.
[PluginPresentation](../desktop/PluginPresentation.cpp) applies validated changes to hosted Qt
widget scopes. It resolves the style for the main window, popups, menus, and tooltips at the surface that owns
the widgets. Separate Qt windows are tracked as they appear so changing or disabling a theme also updates
surfaces that are already open. Protected controls and trusted confirmations stay outside this path.
The [theme background renderer](../desktop/plugin_background.cpp) accepts a local picture through a
host-owned picker. It keeps a bounded copy tied to the package and paints only the permitted areas.

[`UiRegistry.h`](../desktop/UiRegistry.h) owns built-in widget factories. C++ plugins use `PluginV1`,
run in the application process, and require a matching compiler, runtime and ABI.
See [Plugins](plugins.md#native-binaries-and-dependencies) for native loading and dependency trust.

## Build and delivery boundaries

[`CMakeLists.txt`](../CMakeLists.txt) is the source of truth for dependencies,
targets and platform selection. Qt is dynamically linked; SQLite is compiled
from a hash-checked amalgamation. Packaging scripts and configuration live in
`packaging/`; hosted automation lives in `.github/`.

Build, package, startup and interactive UI checks establish different facts.
See [BUILDING.md](../BUILDING.md) and the [release guide](releasing.md) for the
commands and supported package baseline. The [design guide](design.md) describes
the interface direction and distinguishes implementation from earlier concepts.
