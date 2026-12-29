# Workspaces 2.0 design and verification

Workspaces save up to 32 ordered resources in the active profile. Resources include
catalog applications, files, folders, HTTP(S) URLs and browser sets. Application resources use
the library's launch pipeline. Only one automation run can be active at a time.
See the [profile upgrade rules](profile.md#upgrading-launch-scenarios) for existing launch scenarios.

## Persistence and ownership

The catalog worker performs workspace CRUD. The workspace, item, placement, browser set and
[readiness rule](automation.md) tables use the existing migration, rollback and pre-migration
backup. Complete profile backups include these tables. A deleted application clears its link and leaves the item and display
name available for repair. A display name never becomes an executable target.
Updates preserve assigned item IDs and replace the ordered contents atomically.

## Browser set import

The desktop can import the last saved regular HTTP(S) tabs from detected Chrome, Edge, Firefox, Brave, Opera and Opera GX
profiles without an extension. Opera and Opera GX use separate data directories. Firefox writes session recovery
snapshots. Chromium-based browsers write a session command log,
which Fora.Deck reads when its cleartext version is available. Capture selects a snapshot automatically
when there is one desktop window and one snapshot for the browser. **Without tabs** excludes the links
and preserves the tab selection for the current dialog. Otherwise, choose a browser snapshot under
the corresponding desktop window before selecting tabs. The list shows the snapshot source, browser window
identifier when available, and profile. Titles help order the choices. Saved sessions can contain a window that
is already closed, and different profiles can show the same title. New snapshots add choices without replacing
the chosen snapshot or its checked tabs. Fora.Deck saves a known source profile for reopening. An unknown profile
uses the browser default unless you select a profile in the workspace editor. The browser set editor displays the
newest available window from the requested source and lets you choose the launch profile. Session files may lag
behind the browser and may be missing, unsupported, or encrypted.
Fora.Deck reads the session files locally and leaves them untouched. It saves only the links that the user selects.
If the selected browser or profile changes while the import dialog is open, reopen **From browser** to import for the
current selection.

**Read live tabs** is available for Chromium-based browsers that expose `DevToolsActivePort`. Fora.Deck connects
to that port on loopback after the user requests it and reads the tab metadata for the browser's default context.
The browser may prompt for approval. The connection closes when the preview has been collected. DevTools
may lack reliable active-tab titles, last-use times, and tab strip order. Fora.Deck uses the creation order of
DevTools windows when activity times are unavailable. Both import dialogs use locally available favicon data.
Tabs with missing, invalid or oversized favicon data show the standard icon. The preview loads no remote icons.

The Linux test profiles in Opera 141.0.6089.55 and Opera GX 141.0.6089.56 wrote encrypted sessions alongside
cleartext logs that omitted the test web tabs. **Read saved tabs** can use only the cleartext logs. If links are missing,
try **Read live tabs** for tabs exposed by the browser's default debugging context, or paste the links into a browser set.

Development builds configured with `FORADECK_ENABLE_BROWSER_EXTENSION=ON` can also bundle the browser
extension and native host. The extension sends a snapshot of regular HTTP(S) tabs or bookmarks through the native host.
Fora.Deck opens a current-user local endpoint for one import dialog. The import code ties the request to
that dialog. The extension sees the browser profile it runs in. Fora.Deck can show the source and its
session-local window identifier, and labels the profile unknown when the source does not identify it for launch.
The browser and profile selected for launching the set are saved with the ordered URLs. The preview keeps
titles and browser window identifiers in memory for the current dialog. The host can only submit a preview.
It has no workspace launch or management commands. AppImage runs use saved sessions and DevTools for import.
To connect the extension, use an opt-in installed package or development build.

For an interactive check of the default build, put two tabs in each of two windows in a detected profile.
After the browser saves the session,
read its tabs in both **Capture open windows** and **From browser**. In capture, choose the same-titled snapshots
from two different profiles and inspect their tabs and profile labels. Check that a late result preserves a
chosen snapshot and tab checkboxes, then select one tab and run the workspace. Verify that the tab icons come
from the browser and that the selected profile and address are used. In both dialogs, repeat offline with a saved
session containing a cached icon and a tab with only a remote icon URL. Check that the cached icon remains visible,
the other tab shows the standard icon, and checking either tab still works. Repeat with a private window and a
browser settings page.
With Chrome or Edge running and its extension disabled, enable local remote debugging. Choose **Read live tabs**
and confirm the browser's permission prompt. Verify the default context's separate windows and their selected links.
For extension testing, use an opt-in development build or installed package and a clean browser profile.
Repeat the setup separately in Chrome and Edge using **Use browser extension** in window capture and the copied
folder path. In Firefox, confirm the signed XPI if the package provides one or load the temporary add-on from the
copied path in a development build. In each browser, confirm the preview and save selected tabs. Check that a
deliberate opt-out survives an extension update. Keep a second normal window open and make sure you can choose
its snapshot separately. Clear and recheck a browser row,
change child checkboxes, then save and reopen the workspace. Check the link order and captured placement. Placement can be verified only
for a new window with verified process identity. The browser connection remains idle until Fora.Deck opens a
capture dialog. Titles and links are used for that preview, and only selected links are stored with the workspace.
Run the saved set after disabling the extension. Check that the report distinguishes an accepted browser
launch from verified window readiness. See [setup and usage](usage.md#browser-sets).

## Browser launch verification

For browsers added as ordinary applications, a launch without placement or a readiness check finishes
when the system accepts the request. The browser may have used a tab in an existing window.
When placement is requested and the same browser windows are still present after one second,
Fora.Deck stops waiting for a new window. It reports placement separately and leaves existing windows
in place. A browser set can still verify addresses in the background.

For a regular Firefox, Chrome, Edge, Brave, Opera or Opera GX browser set, Fora.Deck checks for a new native
window and a fresh local session snapshot of the selected or unambiguous default profile. It looks for all
requested addresses in one new window, including duplicate counts, queries and fragments. Firefox recovery data
is compared using current tab identities. Chromium-based browsers use the normal window and tab identifiers in
their local cleartext session log. An existing window, reused tabs, a partial log, or an older file left by a
previous run cannot confirm a launch. Private sets skip this check.

If the same profile saves several launches in one update, each set must match a different new window
unambiguously. Fora.Deck only positions forwarded windows if it observed each one appear separately during
its launch step. It never uses the order of the saved windows to assign desktop positions.

The check runs in the background without holding up subsequent resources and updates **Last run** as soon as the
browser writes usable evidence, at most 30 seconds after the launch step. The run stays active and cancellable
until checks end, including any placement read-back. A second run cannot start during this interval.
The report can count a partial set when the fresh snapshot and desktop each identify one new window.
Repeated addresses require separate matching tabs. Several simultaneous sets still require a unique complete
match for every set. An unreadable snapshot has no confirmed count. If the count of existing desktop windows and the initial
session disagree, the run cannot attribute newly saved tabs to this request.
If the file is absent, delayed, encrypted, locked, the profile is ambiguous, or the browser redirects an address
before saving it, the links remain unconfirmed. This does not mean they failed to open. Fora.Deck does not start
remote debugging, use the import extension in the background, decrypt sessions, or write browser files.
Finding URLs in a snapshot does not prove that the websites finished loading.
After a timeout, **Verify tabs again** can check the same baseline against a late snapshot. It issues no
launch or move request. Starting another run discards the previous evidence.

When a running browser accepts a forwarded launch but its session cannot be read, select the resource
in **Last run** and choose **Review window placement…** if available. Check the title and destination
before choosing **Move window**. This option requires exactly one new, distinguishable window
of a previously verified browser process and the original windows still present. A changed window or destination
stops the move. Placement is read back independently. This action never reopens links or confirms addresses.

Fora.Deck checks all regular windows, irrespective of focus or order. Both the initial check and
**Verify tabs again** poll session file metadata at 50 ms intervals. Fora.Deck limits repeated reads of
unchanged files. The browser controls when its session is saved. If the browser forwards the request
to an existing process, placement waits for both the requested tabs and a unique new desktop window. The
initial session and desktop window counts must agree. All old windows must remain identifiable. The new
window must belong to a previously observed browser process with the expected executable, process ID and
creation time. Fora.Deck checks the window identity and geometry again before moving it and verifies the
result with the window manager. If the user moved the window, the evidence is ambiguous or placement fails,
the report can confirm the tabs without claiming the saved position. A cold start uses the usual window timeout.

On Windows a per-monitor-aware browser may [resize itself on a DPI change](https://learn.microsoft.com/en-us/windows/win32/hidpi/wm-dpichanged).
If both dimensions match the DPI ratio and the window reached the requested origin, Fora.Deck can make one
immediate size correction. It rechecks the target, geometry and display first. A different position prevents the correction.

## Capture and execution

Windows and X11 backends enumerate eligible foreign windows asynchronously.
Capture preselects a unique catalog match by verified executable path. If
several library entries match the same executable, the preview requires an
explicit choice. An unmatched window can open the application editor with
its verified executable path or offer an existing library entry through the
manual picker. Saving the detected file to the library selects it in the
preview. A different manual target has no captured placement. Switching between snapshots preserves
individual tab choices. Saving two sets for the same browser requires distinct snapshots. Returning from
review retains the draft and applies subsequent changes to the corresponding capture rows.

After preflight, the coordinator starts ordinary runs automatically and dispatches one item at a time.
Invalid resources and ambiguous window matches are skipped with a reason in the report.
[Recorded actions](automation.md) keep their separate consent and readiness checks.
The report distinguishes launch acceptance, window readiness and placement.
Before reusing a unique window, the coordinator rechecks its handle, process,
executable, title, geometry and maximized state. Opting out of reuse requests a fresh launch and permits
placement only on a newly identified window. Profiles and custom arguments
restrict reuse where window identity cannot prove the selected configuration.
Cancellation invalidates pending work using its run ID and leaves opened
applications running. Each restart begins a fresh run session. New window placement requires the executable
identity and the launched process ID, except for [verified browser handoffs](#browser-launch-verification).

**Retry resource** limits the new run to one unchanged, enabled resource that was skipped, refused or cancelled
before acceptance. Pending launches with an uncertain result and workspaces with readiness dependencies are
excluded. **Edit resource** opens the original workspace at the selected resource and leaves launching to the user.
The diagnostic export uses the coordinator's structured report. Per-step timings such as `accepted_ms`,
`window_ms`, `placement_ms` and `tabs_ms` record elapsed milliseconds from preflight when the fact was observed.
An absent field means the corresponding evidence was unavailable. The export omits names, paths, URLs,
window titles and launch parameters.

## Platform capabilities

| Session | Capture | Reuse | Placement |
| --- | --- | --- | --- |
| Windows | Best effort | Verified identity | Best effort with read-back |
| X11 | EWMH-dependent | Verified identity | EWMH-dependent with read-back |
| Wayland | Unavailable | Unavailable | Launch only |

Placement is stored in fractions of a native monitor work area. If the saved
monitor is absent, the backend uses the primary work area. The destination is
clamped before submitting the request. A matching window is revalidated before
a native action. Minimized, protected or otherwise unverifiable windows are
handled conservatively.

## Verification

Use temporary profiles for migration, backup and application-opening tests.
Exercise the coordinator with a fake backend and controlled launch replies to
test ambiguity, cancellation, readiness and placement independently of window
manager policy. Offscreen startup checks cover initialization. The interactive
matrix and pilot are required for release readiness.

### Release acceptance

Use the candidate SHA and the packages built from that SHA. Compare package hashes with `SHA256SUMS.txt`
and verify the source SHA in the packaging workflow run. Check the candidate ref, PR head and hosted workflow runs
before accepting their results. Record the source or artifact and its hash, OS and desktop session,
compiler and Qt version, fixture, scenario, expected result and actual result for each check.
Report build, CTest, startup, installation and interactive checks separately. Mark unavailable checks as pending.

| Source or artifact | Environment | Checks |
| --- | --- | --- |
| Candidate source and CMake install tree | [Windows and Linux CI](../.github/workflows/ci.yml) | Build and CTest. Verify browser host and extension contents for `ON` and `OFF`. With `ON`, run both import paths through the installed host. |
| Windows MinGW ZIP | Clean Windows, Unicode path with spaces | Verify package metadata, dependencies and startup. Open portable normally, save data, move the entire folder, then restart and verify persistence. |
| Windows MinGW setup EXE | [Windows Release Packages](../.github/workflows/windows-release-packages.yml) and clean interactive Windows | Check XLibrary and Fora.Deck upgrades with profile fixtures, startup after migration, restart, shortcuts and uninstall. Verify the input profile remains available. |
| Linux DEB | [Debian 13 runtime job](../.github/workflows/deb-runtime.yml), without Qt SDK or build packages | Install, check startup offscreen, in Xvfb and in headless Weston, then remove the package. |
| Linux AppImage | Linux x86_64 with a separate portable profile | Check startup, then launch normally, save a workspace, restart, and repeat after moving the image together with its profile. |

Use the [distribution scenarios](testing.md#windows-distribution-and-profile) for package details.
Run the interactive checks below on the candidate packages. Xvfb and headless Weston startup cover initialization.

### Interactive matrix

| Session | Checks |
| --- | --- |
| Windows 11, one monitor | Create, edit, capture, run, reuse a unique window and cancel during readiness. Repeat capture and restore at 100%, 125% and 150% scaling. |
| Windows 11, two monitors | Capture and restore at 100%, 125% and 150% scaling. Move the displays, disconnect the saved monitor, rerun and verify placement on the primary. |
| Windows 10 | Check installed and portable profiles, repeat launch, and verify that minimized and protected windows are handled safely. |
| XFCE on X11 | Capture, activation, move and resize, maximized restore, WM refusal and monitor fallback. |
| KDE on Wayland | Launch an application, file, folder and URL. Test the configured shortcut through the desktop portal. Confirm the UI explains that capture and placement are unavailable. |

On each session, check EN and RU, light and dark palettes, keyboard ordering and selection, large text and narrow
windows. Use a disposable profile from before workspace support with an app and a launch scenario that
has no delays. Check the pre-migration snapshot and verify that the workspace appears once after the
[upgrade](profile.md#upgrading-launch-scenarios) and a restart. Add a layout to the workspace and export a
complete backup. Delete the app from the catalog and verify that the workspace shows the missing application.
Restore the backup and check that the workspace regains its application link and layout.

### Five-person opt-in pilot

Use the [weekly pilot and recording sheets](pilot.md) to compare the original routine with repeat runs.

Use packages from the candidate commit and assign one tester to each interactive matrix row.
Record the package, commit, OS/session, display count and scale for each participant, plus any unrepresented environment.
Use a separate test profile or export a full backup first. Ask each tester to share only observations and any
run diagnostics they choose to export. The export contains status codes and durations. Paths, window titles,
workspace names, and URL contents stay local.

1. Day 1. Ask each participant to create a workspace with three or four resources and run it. Record the time to
   the first useful result, whether help was required, and any error.
2. Days 2–3. Repeat with one app running already. Count expected and unexpected duplicates and placement attempts.
3. Days 4–5. Move windows, remove a test resource, cancel and rerun, and disconnect a display where applicable.
4. Days 6–7. Record voluntary use across the week. Ask which step was unclear, what opened unexpectedly, whether
   the layout helped, and what change would make workspaces worth using regularly.

| Release gate | Record |
| --- | --- |
| At least 4 of 5 finish onboarding unaided within 15 minutes | Times and assistance per tester |
| At least 3 of 5 use workspaces voluntarily on 3 different days | Days per tester |
| At least 80% of testable Windows/X11 placement attempts are acceptable | Successes, denominator and refusal reason |
| Zero data loss, unexpected termination, unsafe moves, critical crashes, corruption or unintended launches | Incident count, details and disposition |

Collect raw counts and qualitative observations. The sample size is five. Review the feedback and repeat the
affected checks on the final candidate.
