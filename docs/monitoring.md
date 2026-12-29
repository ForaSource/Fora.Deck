# Running applications and system activity

Select **Running** in the sidebar. The tray menu and the activity button in
[quick search](usage.md#quick-search-and-keyboard-shortcuts) open the same page. The charts above
the list always cover the whole system.

- **Applications** shows running entries from your library with their icons, stars, tags, CPU and
  memory use. Type a name, alias, filename or `#tag` to narrow the list. Select a row to inspect
  the application, use **Details** on a narrow screen, or right-click for library actions.
  Click the star to change a favorite. The **CPU** and **Memory** buttons put the busiest entries first.
- **All processes** includes background tasks and programs outside the library. It opens automatically
  when the library has no running applications. Use this view to inspect individual windows.

## Read a chart

The CPU and memory charts show up to a minute of live readings while the page is open. Click a chart
or focus it and press Space or Enter to expand it. Repeat to return to the overview. Move the pointer
along the line to read a sample. Gaps in the line indicate missing readings. With [history](#inspect-recent-activity)
enabled, the charts cover the retained samples and the time slider selects the reading shown above each graph.

**CPU power** appears after two compatible processor package energy readings. The value in watts is
the average over the sample interval. Windows uses recognized package or socket channels from the
[Energy Meter Interface](https://learn.microsoft.com/en-us/windows-hardware/drivers/powermeter/energy-meter-interface).
Linux uses readable package energy counters in [powercap](https://docs.kernel.org/power/powercap/powercap.html).
Hardware, driver support and permissions determine availability. A system without those readings still
shows CPU and memory. Disabling CPU monitoring also disables power readings. Package power covers the
processor as a whole and cannot be assigned to an individual app.

## Find a busy or unresponsive application

1. Select **All processes** and choose **CPU** or **Memory** to sort groups by usage.
   Start typing to filter by application, process or
   available window title. An idle process stays searchable. Windows that the Windows desktop reports as
   **Not responding** appear first, even at 0% CPU.
2. Expand a group to select a specific live window. The arrow keys navigate the list. Press Enter on a
   window or use **Switch to** to request activation.
3. Choose **Close window** to ask that window to close normally. The app can ask to save, hide in the
   tray or ignore the request. A window disappearing from the list does not prove that the process exited.
4. Use **Force quit** only if you accept losing unsaved work. Review the app and number of visible
   windows in the confirmation. Expand the details to check the process ID. The command targets one process. It may affect every document
   or window served by that process. Other processes in the group are not selected automatically.

A new reading can reorder the list. Fora.Deck follows the selected window across updates and rechecks its
identity before dispatch. If the title, owning application or process instance changed, select the window
again. Background processes without a verified user window, services and Fora.Deck itself are read-only.
High usage never closes anything automatically. The catalog's [Terminate action](usage.md#running-applications)
has a different scope and can target multiple matching instances.

Window actions require an identifiable application window on Windows or a supported local X11 desktop.
On Windows the page also includes eligible minimized windows. X11 regular close requires the client to
support `WM_DELETE_WINDOW`. Forced termination on Linux requires pidfd support and an eligible unprivileged
user session. Wayland keeps process readings and history available with no direct window actions.

## Read the numbers

- CPU measures a share of the machine's processor time across logical processors. Allow at least two
  samples, normally about 2.5 seconds apart. A dash indicates missing data, including after sleep, a counter
  reset or a new process in a group. Very short spikes can fall between samples. On Windows machines
  with multiple [processor groups](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-getsystemtimes)
  the page can display per-process usage while the system-wide CPU figure is unavailable.
- Memory shows resident bytes (Windows working sets or Linux RSS). Shared pages can be counted more than
  once. The total at the top uses the operating system's physical memory counters. Closing an app may
  free less memory than the group's figure suggests.
- Rows use the library name and icon when available. Other apps use available executable metadata or
  a short name and a fallback icon. Hover over the name for the process filename. You can still search
  for it, including the `.exe` suffix.
- In **Applications**, shortcuts to the same executable may show the same readings.
  In **All processes**, each process contributes once. Processes with the
  same executable path form a group. Helpers running a different executable appear separately. A shared
  browser or IDE process cannot be attributed to one project. Limited-access processes can lack counters.
- **Settings → General → Running applications** controls CPU and memory separately. Saving a disabled
  metric also clears that metric from retained readings. The other metric remains available.

## Inspect recent activity

History starts **off**. Choose **5**, **15** or **60 minutes** to retain readings in RAM.
Use the time slider to inspect a sample, **Peak** for the highest total of the selected metric, or
**Last launch** for the latest sample marked with an application request, scenario start or workspace
start. Launch markers appear on the next sample. Several requests of the same kind can share a marker.
A simultaneous peak alone does not establish a cause. **Live** returns to the current readings.
Historical readings show **All processes** with no window or process actions. Returning to **Live**
restores the previous list when available.

The buffer keeps at most 1,440 samples, with an estimated 64 MiB limit. The actual interval can be shorter
on busy systems. Reducing the duration discards older samples. Increasing it keeps future samples only.
Selecting **History off** clears the buffer immediately. The live charts keep only aggregate values
and timestamps and clear their traces when you leave the page. Exiting Fora.Deck clears retained
readings. The duration preference is saved in the current profile.

History includes timestamps, process names, process instance identifiers, launch categories and usage
measurements. It excludes window titles, executable paths and command lines. The page works locally
without AI or a key. With history off, whole-system sampling runs while viewing the page, during a short
on-demand refresh or for a separately enabled monitoring event. The catalog has its own running detection.

## Count observed starts

The application card shows **Opens via Fora.Deck** and **Last opened via Fora.Deck**. A successful
switch to an existing window can increase that counter. To see new instances, including starts from
another launcher, choose **Running → Observed starts**. Observations start **off** and work
independently of the in-memory CPU and memory history.

1. Review the list of applications with known executables. Search by name or path. Select an entry
   and choose **Exclude application** to skip it. Excluding a program also clears its observed starts.
   **Include application** starts with a fresh reading for that application. Other applications
   continue without a gap. Shortcuts and symbolic links to the same executable share an exclusion.
   Search for any of their names to find the shared row.
2. Choose **Enable observations**. The first reading establishes which processes are already running.
   The table counts new instances seen between consecutive readings. Two independent instances can
   add two starts. Shortcuts to one executable share a count. Child processes of the same program
   are skipped when the parent chain is available. The list shows up to 200 matches with the most
   recently observed starts first.
3. Check **Observation periods** for gaps. The page shows the first and latest reading and the latest
   100 intervals in local time. Each interval includes its start, end and the preceding gap.
   A restart, paused tracking, sleep, an unavailable process list or a clock jump starts a new interval.
   An application already running at that point contributes no new start.
4. **Pause** stops recording until **Resume**. **Turn off** also preserves the existing totals.
   **Clear observations** removes the totals and intervals. It keeps exclusions and the current
   on/off or paused setting. The separate library counter is unaffected.

While observations are enabled, Fora.Deck checks visible process identities about every 2.5 seconds,
even when the page is closed. This alone does not collect window titles, messages, command lines or
CPU and memory readings. A short-lived process, an inaccessible executable or a start during a gap
can be missed. The count cannot tell which launcher was used, which window was active or how long
someone used the app. A zero count provides no basis for uninstalling an application.

On Linux, Fora.Deck can identify the program behind a simple `env` command in a desktop shortcut.
It skips ambiguous shortcuts that identify only a shared interpreter or package launcher, such
as `python`, `sh` or `flatpak`. Running another script with that interpreter does not count as a
start of the shortcut.

The local profile stores aggregate counts, the time of the latest observed start per executable,
intervals, exclusions and the recording setting. The observation file uses profile-specific hashed
identifiers. It contains no executable paths, names or process IDs. Observations and the local grant
are excluded from profile backups. The app writes checkpoints in the background on new starts and
about once a minute during steady sampling. A crash can lose the most recent uncommitted observations.

A new profile or library requires its own opt-in. The local permission uses the library path,
the file identifier and its creation time when available. Ordinary catalog edits keep the same
counts. Restoring a library backup in Fora.Deck installs a different file and starts with observations
off. The previous file keeps its separate local history. If the file changes while recording, reopen
the library to manage observations. Older profiles retain their totals and exclusions, but a permission
saved for a path alone requires you to enable observations again.

If a library returns to first-run setup, observations stay off until you enable them again.
Skipping the tour does not grant permission. Before overwriting a library in place with another
tool, turn off observations. An external rewrite that preserves the file identifier, creation
time and completed setup can look like an ordinary database edit.

Only one instance can manage observations for the same profile and library at a time. If another
instance is using them, close it and reopen the library. Fora.Deck suspends the local permission
before saving a pause, exclusion or clear request. If the summary cannot be updated, the next
launch keeps observations off. If a pending background save fails while you change an exclusion,
observations stay off even if the exclusion is saved. If the profile settings are also unwritable,
the previous permission can remain in effect after a restart. Check the saved state, exclusions
and totals after any write error.

## Manage an installation

Choose **Manage installation** on the application card to open Windows **Installed apps** or an
available Linux software manager. Select the intended installation and review the system's prompts.
Fora.Deck does not run an uninstaller or delete personal data. **Remove from library** only changes
the catalog. On a Linux desktop without a supported graphical software manager, use your distribution's
package manager.

## Developer verification

Run `system_monitor_test`, `desktop_motion_test` and `launch_test` using [CTest](testing.md#existing-automated-checks).
For local profiling, enable [optional benchmarks](testing.md#optional-local-profiling), build
`monitor_benchmark` and run it from the build directory's `tests` folder. This tool uses disposable
profiles, an offscreen page and anonymous aggregate output. It compares idle, live and history-enabled
sampling with 0 and 1,000 catalog entries. The final rows use 512 synthetic processes in 256 groups to
measure buffer sizes and update latency at two retention lengths.
