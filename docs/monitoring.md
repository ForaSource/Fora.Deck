# System activity

Open **System activity** from the sidebar, the tray menu or the activity button in
[quick search](usage.md#quick-search-and-keyboard-shortcuts). The panel works with an empty library.
It lists processes visible to your account, including background tasks and applications started outside Fora.Deck.

## Find a busy or unresponsive application

1. Choose **CPU** or **Memory** to sort groups by usage. Start typing to filter by application, process or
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
On Windows the panel also includes eligible minimized windows. X11 regular close requires the client to
support `WM_DELETE_WINDOW`. Forced termination on Linux requires pidfd support and an eligible unprivileged
user session. Wayland keeps process readings and history available with no direct window actions.

## Read the numbers

- CPU measures a share of the machine's processor time across logical processors. Allow at least two
  samples, normally about 2.5 seconds apart. A dash indicates missing data, including after sleep, a counter
  reset or a new process in a group. Very short spikes can fall between samples. On Windows machines
  with multiple [processor groups](https://learn.microsoft.com/en-us/windows/win32/api/processthreadsapi/nf-processthreadsapi-getsystemtimes)
  the panel can display per-process usage while the system-wide CPU figure is unavailable.
- Memory shows resident bytes (Windows working sets or Linux RSS). Shared pages can be counted more than
  once. The total at the top uses the operating system's physical memory counters. Closing an app may
  free less memory than the group's figure suggests.
- Each process contributes once, regardless of how many catalog entries match it. Processes with the
  same executable path form a group. Helpers running a different executable appear separately. A shared
  browser or IDE process cannot be attributed to one project. Limited-access processes can lack counters.
- **Settings → General → Running applications** controls CPU and memory separately. Saving a disabled
  metric also clears that metric from retained readings. The other metric remains available.

## Inspect recent activity

History starts **off**. In the panel choose **5**, **15** or **60 minutes** to retain readings in RAM.
Use the time slider to inspect a sample, **Peak** for the highest total of the selected metric, or
**Last launch** for the latest sample marked with an application request, scenario start or workspace
start. Launch markers appear on the next sample. Several requests of the same kind can share a marker.
A simultaneous peak alone does not establish a cause. **Live** returns to the current readings.
Historical rows never offer window or process actions.

The buffer keeps at most 1,440 samples, with an estimated 64 MiB limit. The actual interval can be shorter
on busy systems. Reducing the duration discards older samples. Increasing it keeps future samples only.
Selecting **History off** clears the buffer immediately while live readings remain available. Exiting
Fora.Deck clears retained readings. The duration preference is saved in the current profile.

History includes timestamps, process names, process instance identifiers, launch categories and usage
measurements. It excludes window titles, executable paths and command lines. The panel works locally
without AI or a key. With history off, whole-system sampling runs while viewing the panel, during a short
on-demand refresh or for a separately enabled monitoring event. The catalog has its own running detection.

## Developer verification

Run `system_monitor_test` and `launch_test` using [CTest](testing.md#existing-automated-checks).
For local profiling, enable [optional benchmarks](testing.md#optional-local-profiling), build
`monitor_benchmark` and run it from the build directory's `tests` folder. This tool uses disposable
profiles, an offscreen panel and anonymous aggregate output. It compares idle, live and history-enabled
sampling with 0 and 1,000 catalog entries. The final rows use 512 synthetic processes in 256 groups to
measure buffer sizes and update latency at two retention lengths.
