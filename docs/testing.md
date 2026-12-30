# Testing and manual verification

These are existing checks and release scenarios. Run the relevant checks for the changed behavior and respect any task-specific restrictions. A passing build, offline test suite and startup check are separate evidence; none alone proves the complete desktop workflow.

## Existing automated checks

The application builds without `examples/`. CMake registers `plugin_native_test` when the native example is present and `plugin_javascript_test` when the JavaScript workspace, session counter and Violet Mark examples are present.

CTest is enabled by default with `BUILD_TESTING=ON` and requires Qt Test matching the application Qt. Tests use temporary profiles/local fixtures; they do not require real GitHub/Steam access or the user's catalog. Linux portal testing runs inside its own `dbus-run-session`.

```sh
cmake --preset linux-debug -DBUILD_TESTING=ON
cmake --build --preset linux-debug --parallel 4
ctest --test-dir cmake-build-linux-debug --output-on-failure
```

The same commands apply to `linux-release`, `linux-clang-debug` and `linux-clang-release` with their matching directories. For an already [configured Windows build](building.md#windows), including multi-config MSVC:

```powershell
cmake --build build-msvc --config Release --parallel 4
ctest --test-dir build-msvc -C Release --output-on-failure
```

Use `-DBUILD_TESTING=OFF` for an application-only build. Tests and Qt Test are not installed with the application. Current targets and environment settings are in [tests/CMakeLists.txt](../tests/CMakeLists.txt); [CI](ci.md) runs them across its build matrix.

| Test target | Behavior covered |
| --- | --- |
| `catalog_test` | Discovery event coalescing, pending suggestions, source isolation, launch revalidation, JSON import preview, malformed records and limits, metadata transfer, skip/replace conflicts, bulk edits, undo after deletion or conflicting edits, and transactional recovery of moved applications. |
| `file_manager_test` | File eligibility, names and masks with tags, exclusions, saved paths, batch skips and rollback, queued saves during shutdown, favorites and metadata, and added dates from an older index. |
| `search_results_test` | Selection on late answers, combined results, quick search options, favorites and recent items, clipboard formats, previews, PDF locations and video seeking. |
| `organizer_test`, `document_review_test` | Overview thumbnails and drive cards, recent file filters, live rules, overlapping folders, exclusions, document evidence, competing candidates, periods, corrections and offline copies. |
| `attachments_test` | Temporary PNG lifetime, stale selections, destination conflicts, duplicate names, cancellation and ZIP contents where supported. |
| `archive_test`, `archive_view_test`, `photo_albums_test` | Exact comparisons, hard links, existing albums, date conflicts, offline and incomplete copies, restore and path recovery. |
| `storage_survey_test`, `storage_view_test`, `storage_cleanup_test` | Allocations, nested folder navigation, incomplete trees, renames, growth, opt-in snapshots, protected objects, cancellation and trash handling. |
| `desktop_file_test` | Folder permission changes, OCR to attachment, live updates, file actions and selection, My files, favorites and tags. |
| `desktop_motion_test` | First-run tour dismissal and replay across restarts, sidebar tag customization across renames and restarts, drop routing in the add forms, cancellation before confirmation, isolation of asynchronous results, saving the quick-search row count, settings page layout, and update progress and cancellation. |
| `launch_test` | Argument parsing, scenario preflight, workspace launch dispatch and cancellation, history on success or failure, and process monitoring using the test process itself. |
| `profile_settings_test` | Typed settings in backups, malformed values, retention of the destination's credential marker, and preservation of previous settings during restore. |
| `library_model_test` and `path_search_test` | Application filters, ranking and sorting, CPU/RAM display, directory browsing with file metadata, bounded results, cancellation, and calculator queries. |
| `notification_banner_test` | Action activation, replacement and dismissal, deferring discovery during a game, retained suggestions and the countdown when the parent window is hidden. |
| `update_checker_test` | Offline release selection, update errors and cancellation. |
| `plugin_package_test`, `plugin_catalog_test`, `plugin_presentation_test`, `plugin_javascript_test`, and `plugin_runner_test` | Verified package bytes, catalog permissions and confirmations, scoped presentation, the JavaScript examples including Violet Mark in the library, isolation and protocol behavior. |
| `plugin_native_test` | C++ approval and loading with a shared profile staging fixture, ignoring original UI modules, and rejecting an unsafe temporary directory on Linux. |
| `mcp_test` | Runs the actual `--mcp` process with isolated data directories. Checks handshake and discovery, descriptors, resource access, SDK parity, frame bounds and error recovery. |
| `assistant_test` | Checks tool grants, a paired stdio client, transactional edits, one-time arguments, deduplication, cancellation, settings and local response fixtures for both providers. |
| `automation_test` | Covers recording controls, readiness, dependencies, sign-in consent, migration and restoration with simulated clients. |
| `system_monitor_test` | Exercises sampling, package energy deltas, chart visibility, process identity, bounded history, window selection and actions with controlled process samples and window backends. |
| `plugin_manual_test` (Windows) | Compares the manual beside `foradeck.exe` byte for byte with the [plugin authoring guide](plugin-authoring.md). |

The interactive checks below cover OS integrations such as installers, mounted drives and desktop sessions.

## Workspaces

`core_test` exercises schema migration, workspace edits, seeding and restoring complete backups and deleted app
references. Recovery fixtures cover interrupted and committed restores, repeat recovery, a busy profile and
file replacement failures. They check SQLite integrity and links to applications, original scenario records and browser sets.

For the [scenario upgrade](profile.md#upgrading-launch-scenarios), use a disposable older profile.
Include a repeated app, a disabled step, a browser profile and a name already used by a workspace.
Check the copied resources and name. Confirm that a scenario with a delay and one with 33 steps
remain in the profile without creating workspaces. With harmless test apps, start the original delayed
scenario using `foradeck --scenario-id ID` and choose **Workspaces → Cancel run**. Verify that pending
steps stay closed. Delete one copy and restart to check that it stays deleted. Repeat the upgrade with a
backup of the older profile.

`workspaces_test` uses a fake window backend for capture confidence, normalized geometry,
preflight, typed resource dispatch, ambiguity, PID filtering, cancellation, stale results and readiness timeouts.
`desktop_motion_test` exercises `@` search through the quick-search keyboard path and imports saved sessions from fixtures.
Its `workspace_browser_report` cases use the same coordinator from the main page and quick search, with a
controlled window backend and synthetic cold and warm Chromium sessions. They check late partial evidence,
placement on a second monitor and the final on-screen status. `workspaces_test` also covers cancellation during
verification and a timeout followed by an observation-only recheck.
Both browser import dialogs are checked for local icons, standard icons, tab selection and absence of favicon requests.
With `FORADECK_ENABLE_BROWSER_EXTENSION=ON`, it also sends test snapshots through the native host for capture and import.
The Windows and Linux extension jobs repeat those cases using the executable from the CMake install tree.
`launch_test` checks browser set arguments and `core_test` checks browser set persistence and profile recovery.
Use the [interactive import checks](workspaces.md#browser-set-import) for real Chrome and Edge and a Mozilla-signed Firefox XPI.
Run the [interactive matrix](workspaces.md#interactive-matrix) and [pilot](workspaces.md#five-person-opt-in-pilot)
for release verification.

## Automation, activity and AI

Use the [recording walkthrough](automation.md), [activity checks](monitoring.md) and [AI command reference](assistant.md#command-reference)
with a temporary profile. For a separate manual Windows check, use a disposable client in an unlocked session
and keep its window visible. A restrictive sandbox can prevent the current-user local server from listening. Verify this
separately before diagnosing an MCP failure. Run the permission page in both languages and themes. Confirm that
disabling AI during a request closes the connection and that restoring a backup grants no AI or login access.
The tests use synthetic responses and never need a provider key. A live provider check is a separate, billable
opt-in action. Record human trials separately using the [pilot worksheet](pilot.md).

Linux CTest runs the native system sample separately as `system_sample_integration`. The regular monitor
suite uses fixed process snapshots and window backends for action checks. Keep the build directory under
your home directory so cleanup fixtures run outside protected system paths such as `/var`.

On Linux with XCB, RandR and XRes, use a dedicated local X11 display with an EWMH window manager and run
`FORADECK_TEST_X11_WINDOWS=1 QT_QPA_PLATFORM=xcb ./cmake-build-linux-debug/tests/system_monitor_test native_x11_window_pair`.
This moves a fixture window, rejects a stale process identity and closes each of its two windows independently.
The Wayland backend test verifies its launch-only limits separately.
On Windows, open two disposable windows in one application. In Running, request a close for one
window and cancel the confirmation. Verify both remain open. Confirm a second request and check that
only the selected window closes.

## Startup checks

`--check-startup` creates the application/window and catalog in a temporary profile, then exits. It must not modify the normal/portable profile and does not perform the startup network update check.

```sh
./cmake-build-linux-debug/foradeck --check-startup
QT_QPA_PLATFORM=xcb xvfb-run -a dbus-run-session -- ./cmake-build-linux-debug/foradeck --check-startup
QT_QPA_PLATFORM=offscreen ./cmake-build-linux-debug/foradeck --check-startup
```

For Xvfb install `xvfb`, `xauth`, `dbus-x11` and Qt xcb runtime dependencies. Offscreen startup cannot prove a visible window, hotkeys, tray integration, multi-monitor behavior or a real Wayland session.

## Windows distribution and profile

Use the [Windows packager](releasing.md#windows-packages), unpack its entire ZIP to a writable directory with Unicode/spaces, then check the unpacked application root:

```powershell
./.github/scripts/check_package.ps1 -PackagePath 'path/to/unpacked/Fora.Deck' -Compiler mingw -BuildPath cmake-build-release
Get-FileHash 'path/to/package.zip' -Algorithm SHA256
```

Use the build directory that produced the ZIP. Its `packaging-config.json` records whether smart search
was built and the expected SHA256 hashes for ONNX Runtime and PDFium. For MSVC use `-Compiler msvc`.
Compare hashes with the output's `SHA256SUMS.txt`. The script checks dependencies, matching Qt sources, licenses and compiler runtime, then starts a copy with Qt/toolchain paths removed, from another working directory. It checks portable/installed startup modes and preservation of sentinel profile files. The original unpacked package is preserved. Logs go to `build/package-check/`.

Before public distribution, use a clean Windows system without Qt or the compiler toolchain and a backed-up/test profile:

1. Launch portable normally. Add an application, tag it and save a workspace that opens it. Change a setting, exit fully through the tray menu and restart. Check persistence under `data/` beside the executable.
2. Move the complete portable directory to another Unicode/space path. Check launch and persistence independent of the current working directory.
3. Run `--check-startup` and confirm existing data is unchanged. With write permission removed from a disposable portable directory, normal startup must report failure instead of silently selecting another profile.
4. Install the setup EXE without administrator privileges. Confirm the installed directory has no `portable.flag` and uses the installed profile locations in the [profile guide](profile.md). Check persistence, upgrade and uninstall without losing the user profile.
5. Verify upgrade from an older MinGW installation and the [update scenarios](#updates). A successful installer launch is not proof of completed installation or preserved data.

Portable and installed profiles are separate. Back up and stop the application before manual profile moves or upgrade checks.
Run the [Windows package workflow](ci.md#events-and-coverage) for automated upgrade coverage on a disposable runner.

### Windows service checks

`profile_settings_test` uses simulated service state, installer decisions and protocol replies.
It covers the two offer orders, concurrent requests, repeated sign-in, refusal, cancellation,
incompatible protocols, permission denial, missing replies, updates and removal without using SCM.
For a client-only configuration, check that the application target has no service build or signing
dependency and that no local package is installed. In a separate local build, check that the signed
manifest covers the exact MSI and image for that configuration. A missing or mismatched package
must leave ordinary scanning available without offering installation. Verify the status in
**Settings → File search** without approving a machine-wide change.
Check that a second client build with unchanged service inputs keeps the same MSI hash.
Rebuild with changed service inputs and verify that the client rejects an earlier MSI with
the same version. With the new build's own verified MSI, **Update Fora.Service** must be
available for a different registered product at the same version. A timeout with a matching
product, a missing or unverified package and a higher installed version must not enable an update.
When installation finishes during a file scan, the follow-up refresh must preserve the
original drive identity unless the user explicitly requested a full refresh.

Both Windows package checks reject a loose service executable and verify any configured MSI.
The [MSI layout check](../packaging/check_service_layout.ps1) reads the generated installer tables
without running the installer. It checks the image, folder and service permissions, startup mode,
first-install collision guard and upgrade sequence. Use `-LocalBuild` to check the inclusive
upper version bound for local updates. The default check requires an exclusive upper bound
for distribution. Both checks require a downgrade block. Distribution also requires a trusted Authenticode
signature and matching SHA256. A successful layout check alone does not establish trust.

The same suite uses synthetic NTFS records and a simulated transport for
[`VolumeIndex`](../src/VolumeIndex.h). It covers truncated records, unsupported versions,
parent cycles, lost rename records, removed ancestors, moves during enumeration, hard links,
permission gaps and a restart between receiving and applying a change. It also checks that
changing the profile, user, drive, journal, folder selection or request generation cannot
publish stale results. These cases do not require a service, a volume handle or a real scan.

On an authorized disposable Windows system, verify that starting in the tray, restoring a tab,
and both startup checks never request administrator approval. Test a signed package and an ordinary
build without a package. Exercise both entry points in both orders with two local accounts. Check that
declining UAC keeps ordinary scans available and that a second profile can use an installed service.
After the idle timeout, opening the settings page must report the stopped service without
starting it. As a standard user, choose **Check status** and verify that the service returns
to ready without UAC. The local pipe must allow reading attributes and checking its owner
without granting clients the right to create a server instance. A denied connection must
leave the service registered and ordinary scanning available.
With two different local builds of the same version, install the first and choose **Update Fora.Service**
in the second. Cancel the prompt and check that the original product remains registered. Confirm the
update, then check that only the second product is registered, its image matches the second package,
the service connects and the update action disappears. Verify that an interrupted upgrade restores
the prior service. Confirm the service stops when the
last client leaves, remains available during another user's request, and cannot be reconfigured by a
standard user. Recheck a revoked folder permission during enumeration. Do not use personal folders.

## Linux packages and desktop

Verify checksums from the package directory with `sha256sum --check SHA256SUMS.txt`. Test AppImage offscreen and through X11/Xvfb, then interactively in the intended desktop. Check normal launch/restart, profile persistence, moving the AppImage together with `<filename>.data`, and that `--check-startup` leaves existing data unchanged.

Install, launch and remove the DEB in a **clean Debian 13 without Qt SDK or build packages**. The
[Debian runtime job](../.github/workflows/deb-runtime.yml) installs the built artifact in a fresh container, runs
`QT_QPA_PLATFORM=offscreen foradeck --check-startup` with the package's runtime dependencies, and repeats startup using Xvfb
and headless Weston. It then removes the package and checks that the executable is gone.
See [the compatibility baseline](releasing.md#linux-compatibility-baseline).

Check discovery, launching, process status, tray behavior and autostart on the target desktop. X11 hotkeys/window activation and Wayland compositor restrictions need their own sessions; an offscreen run cannot establish them. Check DPI and multiple monitors where relevant.
Open the system software manager from both the AppImage and the installed build. Check the manager's
`LD_LIBRARY_PATH`, `QT_PLUGIN_PATH` and `QT_QPA_PLATFORM_PLUGIN_PATH` against the original desktop
environment, including unset and explicitly empty values.

## Import and scanning

Use a disposable profile or copy. Catalog JSON format 1 contains applications and assigned tags; it is not a full profile backup. See [catalog management](catalog.md).

1. On Linux, export an entry such as `/usr/bin/sleep`, import it into an empty profile and compare path, arguments, working directory, favorite state and tags.
2. In a multi-entry JSON file, make the second `favorite` a string or its path relative. The error should identify the entry/field and import nothing, including the first entry. Also check invalid tags, NUL, empty names, invalid root JSON, unsupported version and wrong `applications` type.
3. Scan twice and inspect added/duplicate/skipped/error counts. Open and copy details from the library and settings; reasons should identify sources and full paths.
4. Cancel discovery and, separately, candidate saving before commit. Compare data with the original: no partial additions should remain. Retry immediately. Cancellation is unavailable during commit; a late request must not be reported as a rollback.
5. On Windows, save an application from a versioned package in a workspace in a temporary profile.
   After an update removes the old EXE, reopen the library. Verify that the original card points to the
   installed version, the workspace can use it and capturing its window finds the existing card. Check a
   separate helper in the same package as well. A repeat scan should offer neither a duplicate nor removal.
6. Under **Settings → Library**, add a temporary shortcut folder. With the window open, copy in two prepared
   shortcuts to the same launch configuration. Check for one notification, choose **Later** and return through
   **Library actions → Review application changes**. Change one shortcut's arguments and check both variants.
   Ignore one, add the other and verify the choice after restart. A shortcut removed before confirmation
   must never be added from the old preview. Repeat with a selected game running and check for the notification
   after the game ends.

## Search and files

For [smart search](usage.md#smart-search), `content_search_test` exercises folder boundaries, image decoding,
cache reuse and invalidation. `content_formats_test` creates small documents and checks text matches, invalid inputs,
program-file exclusions and reindexing after edits. Restart with an unchanged, an edited and a removed document.
Check the reuse count and confirm that the original scope did not trigger a new full scan.
In a disposable profile, enable Basic, leave Smart search unrestricted, download the model and
search for an image with a numeric filename in both windows. Switch between names and descriptions,
change the query while the first result is pending, then pause, clear and disable indexing. Confirm
that a stale selection cannot be opened, and that filename search and favorites still work.

Optional CPU integration cases use `FORADECK_SIGLIP_FIXTURES` pointing to a private fixture directory
with the three verified files under `model/` and the reference photos under `photos/` (dog and balloon
as `0332.jpg`, two partial matches and one unrelated image). For the video cases, provide a silent clip
under `video/0481.mp4` with a two-second black intro followed by that image until second eight. Additional
containers with the same scene can be placed in the same folder. Run `content_formats_test`, `content_search_test` and
`desktop_motion_test smart_search_uses_both_windows` directly. Set `FORADECK_TEST_PLANE` to the absolute path
of a test photo of an airplane to exercise Russian and English queries in both search windows.
Set `FORADECK_TEST_OCR=1` on a machine with local English OCR to run the synthetic screenshot checks.
`desktop_file_test screenshot_to_attachment` creates three long filenames with distinct Client, Editor and
Server errors. A fourth file arrives while the query is visible. The test covers direct OCR consent
and the action offered after a name search, including cancellation and changing the proposed folder.
Check both search windows, including the difference between copying a selected query and copying a local file. Run `file_manager_test` with
`FORADECK_TEST_LARGE_WATCH=1` for the larger watch fixture.

For a native transfer check, open a local draft in a separate application that accepts file URLs.
Use a disposable image and document, including a non-ASCII filename. Drag the image from the
library, quick search and the F3 preview. Add both files to the attachment set and drag a row into
the draft. Repeat with **Ctrl+C** and paste. Verify the received bytes, the original paths and the
presence of both originals. Discard the draft without sending anything. Run the prefilled attachment
and smart folder checks with a screen reader active to exercise selection at window creation.

Verify that removing a sample restores the previous query, a manual pause survives game exit and
resuming a partly indexed clip keeps earlier moments. Test a real multilingual Whisper model separately.
The offline catalog tests use a substitute transport and small deterministic objects.
They cover cancellation, interruption, a bad final digest, a rejected runtime and preserving the
previous package. The format tests use synthetic GGML headers and tensor layouts. Hardware
suitability and recommendations are evaluated using fixed resource and measurement data.
Open [Manage models](usage.md#local-models) in a clean offline profile, inspect the PC and
switch categories. Verify that no download starts. Cancel a confirmation and check that
the active package and search permissions are unchanged. In a separate disposable profile,
remove a managed package with an unrelated file in its directory and detach an external
speech model. Both unrelated files must remain.

The separate network check is opt-in.
Set `FORADECK_TEST_MODEL_DOWNLOAD=1` and `QTEST_FUNCTION_TIMEOUT=1500000`, then run
`content_search_test install_from_pinned_source` directly to allow time for the 1.43 GiB transfer.

Use a disposable profile and a small folder of documents, images, unsupported executables, and hidden/build subdirectories.

1. Check names, aliases, tag combinations, exclusions, initials, typo suggestions, and English/Russian layout correction in both search surfaces.
   Compare match categories and positions before checking favorites and usage ordering. Clear the query and sidebar filters when checking the full catalog.
2. Enable Basic file search, add an additional recursive folder and file/folder exclusions, save, and refresh the index. Check plain names, extension filters, `*.pdf` and `report-??.txt` masks;
   excluded files must stay absent. In the library's Files workspace, an empty query should show eligible indexed files.
3. Switch file search Off during scanning, then back to Basic or Full. Off must stop indexing; enabled modes must resume it. Change the query and folder scope while work is pending;
   old results must not overwrite the new query or scope. Check Basic depth limits and recursive standard/additional folders.
   Confirm Full is marked not recommended. Check the Applications / Files switch in the library and
   **Search options → Search scope and filters** in quick search for each enabled mode.
   With Selected folders only, check that an unrelated sibling stays outside the index. Simply visiting
   Smart search must not authorize reading document contents.
   Switch sources during a pending quick search. Check that the library keeps its selection and
   filters on **Esc**, including in a smart folder. Reopen quick search and verify **All** is active
   with the scope controls collapsed. Test **Search options → Open Fora.Deck** with both an app and
   a file selected. Verify that the query and corresponding result type reach the library.
   Check that favorites precede recent items, **Clear recent** keeps favorites and hidden locations stay
   out of the empty search. In **All**, verify that late files preserve the selected application and that
   additional matching applications remain reachable below the files.
   In the main window, check indexed results and favorites. Check list/cards views, the result count,
   sorting, tag editing, `#tag`/`-#tag` with names, extensions and masks, sidebar tags and the **Favorites only** star without leaving file mode.
   Restart a disposable profile and verify file tags/favorites persist independently of My files. Check both switch directions,
   rapid reversal, resizing, disabled animations and a pending search; file actions must never target the selected application.
   Check associated-application icons and portrait/landscape image previews in the list, cards and quick search, including
   EXIF rotation, transparency, unsupported/corrupt images, Unicode paths and files removed while loading. Scroll through
   more than 32 uncached entries and switch modes during loading; icons must keep updating without moving selection.
   Check default extension groups (case-insensitive alphabetical order) and newest-added-first order inside each group,
   in the main file list. Check the sort menu and visible date header. Extensions stay in the file name.
   Refresh an old index twice: migration must retain its files and added dates must remain unchanged by the second scan.
   Check equal dates, unknown dates, saved files outside the current scan scope, and changing paths while date lookup is pending.
   In file mode, the main workspace hides application rows. Check that the details pane collapses
   when selection clears. Switching modes must keep the mode choice reachable.
   Disable indexing while files are selected:
   both mode controls must disappear and application search must return. Re-enable indexing and check the choice again.
   Search during scanning and keep a query open: progress and application discovery must not move its results.
   Add a matching document and refresh the index. The new match should appear after the scan without retyping the query;
   a still-matching selection should remain selected.
   Restart after a completed scan. The cached index should remain searchable during background reconciliation.
   Manual refresh must bypass the full-scan interval.
4. Save a result to **My files → Saved**, restart, and check persistence. Removing it from Saved must keep the disk file.
   Open files to check usage ordering, then clear usage history. Restore a full profile backup and confirm saved paths and history return.
5. Check keyboard result actions, calculator copying, and direct folder browsing separately from indexed search.
   Check that **Alt+1** through **Alt+0** stay visible beside the first ten results without pressing
   a key. Check **Tab**, right-click, **F3** and returning from a file preview. Try 3 and 10
   visible rows on a narrow screen at increased text scale. Inspect both themes against light, dark and
   busy backgrounds. Check [blur and the opaque fallback](design.md#material-and-responsive-design-goals)
   for readable titles, secondary text and selection during resizing and with animations disabled.
   On Windows, compare the colors after reopening over a different background. Confirm that there is
   no rectangular fill beyond the rounded corners, and turn off the effect in Appearance. Check
   application icon edges at 100%, 150% and 200% display scaling with a multi-size ICO.
   Hover over a file while an application is selected, then select that file with the keyboard.
   Check for a single rounded highlight without a second outline. With each
   [example theme](plugins.md#visual-customization), check the search field, text matches and number
   shortcuts against the glass. Disable the theme and verify that the original colors return.
   Inspect the upper-left and lower-right gradients for bands or flicker on a plain background.
   Exit while scanning and restart; verify shutdown and subsequent indexing without using the normal profile as a fixture.

## Folder comparisons and recovery

Use disposable files and a separate temporary profile. Open **My files → Backup and restore** and try
each task. Check that the form asks only for the folders it needs. Change a path or use **All tasks**
to switch tasks and confirm that read permission resets. Declining a read or cancelling a copy must
leave the originals and existing destination files intact.

1. Compare 120 pictures with 84 byte-identical copies under different names, 11 resized candidates and
   25 missing files. Inspect the proposed paths and size. Only missing files should be selected automatically.
   Choose **Remember these folders…**. Check both paths, cancel and confirm that protection settings
   are unchanged. Repeat with **Save** and verify both paths under **Folder protection**.
2. Disconnect the destination, replace its mount with another volume and reconnect the original. Check
   that no old report confirms a live copy. Repeat with low space, a name conflict and a concurrent edit.
3. Make a folder backup on a second physical device. On another computer with an empty profile,
   disconnect the source, verify the backup and restore to an empty folder. Compare every byte, including
   zero-length files. Check that an absent empty directory or modified file prevents a complete result.
   Interrupt a separate backup after the description is written. Check the incomplete backup and use
   **Resume this backup**. Confirm that only missing files with unchanged originals are offered.
4. Open **My files → Drives** without choosing a drive. Check that the first drive stays idle.
   Choose a disposable drive from the list and from **Overview**. Both actions should start a scan
   without enabling file search or saving history. While the tree fills in, rapidly expand, select,
   sort and open branches. Pause and check that the latest sizes appear with the same folder and
   file selected. Switch drives mid-scan and verify that the previous tree cannot return.
   Measure an isolated tree with files in the root and two subfolders. Compare **Size** and
   **Allocated** for sparse data. Expand **[Files]** and check that each percentage uses the real
   parent directory. Sort by each column, change units and navigate with **Enter** and **Up**.
   Repeat with and without the service. On a fixed NTFS volume without an active journal,
   verify that a current service completes the measurement and that an older or missing
   service uses the local NTFS reader. Confirm that the journal state remains unchanged.
   Compare the elapsed times on the same folder and account, separating first and repeated
   runs and leaving history off. Check a saved comparison separately. A file with an
   additional hard link or changed metadata must stay out of cleanup.
   Stop during a preview and verify that no history or
   cleanup action uses the partial tree. On a disposable NTFS drive, interrupt one service
   request and check that completed branches remain and the local retry counts each file once.
5. Measure the tree before and after controlled growth, a rename and a move. Compare allocated
   space with the operating system. Confirm that inaccessible data stays separate and that protected
   paths cannot enter the trash review. Use a disposable user and an isolated trash directory for any
   actual recycling. Check that cancelling or losing trash access leaves the files in place.

## Updates

Use [the update guide](updates.md) for channels, installer eligibility and expected behavior. Check both manual requests and the normal startup notification; `--check-startup` skips networking.

1. Verify current/newer local versions never offer a downgrade. Stable excludes GitHub prereleases; Preview includes them. Version ordering follows SemVer, not publication dates. Change channels during a request and confirm the previous channel's installer cannot be used.
2. On an older installed Windows copy, check version confirmation, cancellation, retry, progress and closing settings during the request. Cancel/failure should leave Fora.Deck open and remove the partial download.
3. Accept a valid update: the ordinary interactive Inno Setup wizard should use the prior installation directory and Fora.Deck should exit normally. Confirm completed installation, preserved profile and new version startup.
   When upgrading a build from before the rename, check that the standard Start Menu and desktop shortcuts are
   replaced by Fora.Deck shortcuts without duplicates. Repeat with desktop-shortcut creation unchecked:
   an already existing desktop shortcut should keep working under the new name.
4. For portable, Linux, or a release without an eligible installer/digest, verify the confirmed action opens the specific release page.
5. Check offline operation, timeout, API limit, malformed metadata, size/hash mismatch and failure to start the installer. Errors must be visible and retry remain available.
6. Repeat checks without a token inside 60 seconds, then with a token inside 5 seconds. Results, errors and cancellations retain the interval across settings close/reopen; reading the cache must not extend it. After expiration, a new request should run. Token/channel changes must not reuse an unrelated cached result.

## Optional local profiling

The optional timing tools run separately from CTest and are excluded from installation.
The poll tool reports the number of distinct paths and fails if sampling fails. The monitor tool measures
idle usage with the panel hidden and live usage with the panel visible. Each retention period starts with
an empty history. The output includes visibility and the number of updates during the measurement.

```sh
cmake --preset linux-debug -DFORADECK_BUILD_BENCHMARKS=ON
cmake --build --preset linux-debug --target poll_benchmark monitor_benchmark
QT_QPA_PLATFORM=offscreen ./cmake-build-linux-debug/tests/monitor_benchmark
QT_LOGGING_RULES=foradeck.poll.debug=true ./cmake-build-linux-debug/tests/poll_benchmark
# The same logging category is available in the application:
QT_LOGGING_RULES=foradeck.poll.debug=true ./cmake-build-linux-debug/foradeck
```

Multi-config Windows builds place the executable under `tests/<configuration>/`. Do not run profiling when the task excludes benchmarks.

## Plugin release checks

- On the Plugins page, save the authoring guide and compare it with the embedded MCP resource.
  Check the local server with the [MCP configuration](plugins.md#local-mcp-server) from the installed build.
  Confirm that a malformed UI batch leaves the previous layout, theme, pages and panel unchanged.
- Enable the [session counter](../examples/plugins/javascript-pages), select **Counter** below **Plugins**
  and click **Add one**. Switch to the library and back, check the count, then disable the plugin and
  verify the sidebar entry disappears.
- Test large text, narrow windows, keyboard navigation and a panel update during editing.
  For backgrounds, try PNG and JPEG, a corrupt file, extreme aspect ratios, both themes, list and
  card views, replacement, removal, disabling and a changed package digest. Keep original files intact.

- On baseline Linux CI, `FORADECK_REQUIRE_PLUGIN_SANDBOX=1` makes missing Bubblewrap namespaces a failing
  check for the runner suite. Normal local runs retain an explicit skip for the positive runner cases when
  namespaces are unavailable. The test for a missing launcher and the direct unsandboxed worker rejection do
  not require namespaces.
- On native Debian 13 with Bubblewrap and user namespaces enabled, run
  `QT_QPA_PLATFORM=offscreen /usr/bin/foradeck --check-plugin-sandbox` for the installed DEB. Run the same
  argument on the AppImage (set `APPIMAGE_EXTRACT_AND_RUN=1` if FUSE is unavailable). This is separate from
  `--check-startup` and must succeed on both package types before the release is marked verified.
- For Windows x64, run `foradeck.exe --check-plugin-sandbox` from both the portable package and a clean
  installation. The check starts the packaged JavaScript worker, waits for readiness after an isolated theme
  request, and returns a nonzero exit code on failure. It does not read or write a user profile.
- In a disposable GUI profile, load the source-tree Midnight Tide theme and select it without granting catalog
  access. In dark and light modes inspect the blue-green library frame and rows, the mint selection with a
  dark green navigation stripe, the active and inactive glyph colors, and the amber filled stars. Check the
  tinted mark in the sidebar, title bar and tray. Check the colors of the Quick Search window,
  menus, and tooltips. In **Add** and **Add application**, check that the drop prompt remains readable before,
  during, and after a valid drag. Disable the plugin and confirm the built-in appearance returns.
  Check that the fixture is absent from all release archives.
- On an installation created by the current Windows installer, check that the Start menu and optional desktop
  shortcuts display the themed mark in both small and large views. Disable the theme and check that both shortcuts
  show the default mark again.
