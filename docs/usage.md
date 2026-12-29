# User guide

[Documentation index](README.md) · [Catalog management](catalog.md) · [Profiles and recovery](profile.md)

## First launch

The quick tour opens the first time you open the library, including for existing profiles that have no tour record yet.
If you start in the tray or quick search, the tour waits until you open the library.
Choose **Skip tour**, close the window, press **Esc** at any step or choose **Finish** to dismiss it for this profile.
Choose **Find a file** to [search a folder of screenshots](attachments.md#find-and-attach-a-screenshot).
You can do this with an empty application library.
You can take the tour again from **Settings → Quick help**.
Both **Quick help** and **About** link to the [ForaSource website](https://forasource.github.io/) and
the [documentation index](README.md). To report a problem, open **About → Support**.

To find installed applications, add one manually, or restore a complete profile backup, open the welcome screen
from **Settings → General**.

Choose the interface language in **Settings → General**, then restart. The system language is used by default when supported,
with English as the fallback. Appearance settings control the theme, text size, and interface animations.
In the full Settings sidebar, type a topic such as `language`, `theme` or `backup` in **Find a setting**.
Press **Enter** to open the first matching section or **Esc** to clear the filter.

## Overview

The library opens first. Choose **Overview** for a chart of used and free space on each local drive.
Select a chart to start a one-time scan in **My files → Drives** and
[explore folder sizes](storage.md#read-the-breakdown). This leaves your file search settings unchanged.

Up to five recent files appear with thumbnails or file icons. Select a file to preview it or add it
to [Attachments](attachments.md). Overview also shows changes from saved measurements and the last
checks of [important folders](archives.md#important-folders-and-removable-drives) when available.
Historical counts describe the last comparison. Reconnect the original drives and check again to confirm a copy.

Use **My files** to manage files and storage. Choose the tab that matches your task.

| Tab | What you can do |
| --- | --- |
| [Saved](#file-search-and-my-files) | Keep links to individual files without moving them. |
| [Smart folders](organizer.md) | Save a search that updates automatically, collect attachments or check a document list. |
| [Drives](storage.md) | Measure a drive or folder and explore which subfolders take up space. |
| [Backup and restore](archives.md) | Compare folders, find duplicates, back up files or restore a copy. |

Use [Workspaces](#workspaces) to open a project's apps, files and browser tabs in the order you choose.
Settings and help are at the bottom of the navigation pane.
When the window is too narrow for the current text size, choose the **Navigation** button in the upper left.
Choose a section or press **Esc** to return to the current search. A wider window restores the sidebar.

## Application search

Choose **List** or **Cards** from **Library actions** (…) to change the view.
Click the star beside the sort menu for **Favorites first**. Click it again to return to the previous order.
Choose **Library actions → Favorites only** to show just starred apps. Clear it to see the full library.
Switching views keeps the selected applications. Use Ctrl/Shift for multiple selection;
the footer then offers tag assignment, removal and clearing the selection.
Right-click an application or use its actions menu for launch options and editing.
Supported browsers offer normal and private windows and can list detected local profiles.
**Library actions** contains availability refresh, discovery, the last scan report and undo removal.
Use **Add** or press **Ctrl+N** to choose or drop local files. Fora.Deck opens an application editor, a batch import,
or a **My files** draft based on the selection. You can also drop files onto the main window.
Use **Add application manually…** to paste a path or enter a Steam AppID, Windows settings URI or AUMID.
Review the suggested name and target in the editor, then click **Add**.
Open **More options** for **Launch settings**, including launch arguments and a shortcut key, or choose a target such as a Steam game.
Use **In the library** to set tags, favorites, or search aliases.
Choose **Library actions** (…) → **Find installed applications** to start discovery.
Right-click a sidebar tag to choose its **Icon** or **Color**. These choices are saved in the current profile.
The details pane shows **Opens via Fora.Deck**, the last opening in local time, the global hotkey and aliases.
Switching to an existing window can also count as an opening. [Process observations](monitoring.md) have a
separate opt-in history. Where supported, the card can open the system's installation manager.
Removing an entry from the library leaves the installed application in place.
**Quick actions** shows the current keyboard shortcuts for opening the folder, copying the launch target
and requesting a new instance. Applications may reuse an existing window.
On narrower windows the inspector is hidden. **Details** opens the selected application's dialog.

Search by application name, executable filename, or aliases from **Edit application → More options → In the library**.
Search handles case, repeated spaces, Unicode normalization, initials such as `vsc`, word prefixes,
limited typo correction, and English/Russian keyboard layout mistakes: `пщщпду` can find `google`.

Whole words rank before prefixes, substrings, abbreviations, and typo suggestions. Within matching groups,
favorites, usage count, and recent use help order results. Match category and position in the name determine relevance;
otherwise equivalent literal matches precede layout-corrected matches.
The selected sort mode breaks remaining ties in the library.

| Query | Result |
| --- | --- |
| `code` | Apps matching “code” in their name, filename, or aliases. |
| `#dev` | Apps tagged `dev`. |
| `#work #chat` | Apps with both tags. |
| `#work -#games` | Apps tagged `work`, excluding those tagged `games`. |
| `#dev code` | Apps tagged `dev` that also match “code”. |

In **My tags**, click a tag to filter by it. Click a selected tag again to remove that filter;
click another tag to switch to it. Hold **Ctrl** while clicking to add or remove individual tags.
When several sidebar tags are selected, applications must have all of them.

Tag conditions are exact and all must match. An unknown required tag gives no matches;
an unknown exclusion hides nothing. If an app is missing from results, clear the query and check the selected section and sidebar tag.

## Running applications

Open [**Running**](monitoring.md) for system charts above your running library apps.
The list shows tags, CPU and memory. Switch to **All processes** to inspect programs outside the
library and their windows. This view also works with an empty library.

Running entries also show CPU and RAM usage in library cards, details and tooltips.
Values refresh about every 2.5 seconds. CPU is a percentage of total logical
processor capacity measured between samples; the first reading needs two samples. RAM is the sum of resident
memory (Windows working sets or Linux RSS) of matching processes; shared pages can be counted more than once.
An em dash means a measurement is unavailable. Monitoring covers processes matched by the existing application
identity, rather than every descendant or helper executable.

Select a running app to see its CPU and memory charts below **Terminate** in **Details**. Each chart
shows up to a minute of readings for the selected app. Click it or press Space or Enter to expand or
collapse it. Switching apps starts a new trace. On a narrow window, use the **Details** action.

**Settings → General → Running applications** has independent **Show memory usage** and **Show CPU usage**
switches, both enabled by default. Save settings to apply them without restarting; disabling a metric also stops
collecting it. Process detection continues so the running section and window switching still work.

Use **Terminate** in details, quick search or the application's context menu to force terminate its currently matching
processes. A confirmation warns about unsaved work. All matching instances are affected, including those opened
outside Fora.Deck; entries sharing the same executable can refer to the same processes. The catalog entry is kept.
Access failures appear in the notification banner. Fora.Deck refuses to terminate itself through this action.
On Linux, safe termination requires kernel support for `pidfd_open` and `pidfd_send_signal` (Linux 5.3+).

## Quick search and keyboard shortcuts

Open quick search with **Ctrl+Alt+Space** by default. Favorites appear first. Start typing to search
applications and, when enabled, [files](search-results.md#choose-what-to-search) together.
Use **↑/↓** or scroll to reach more matches. Press **Enter** to open the selected item.
In **Settings → Appearance**, set **Visible results in quick search** to 3–10 rows.
The default is five, subject to available screen space.

**Settings → Appearance → Use a glass background in quick search** is on by default.
On Windows, opening the launcher samples a small grid of colors from the area behind it.
The colors stay in memory until you close the launcher. They are never saved or sent.
Turn the setting off to skip sampling and use an opaque panel. See
[background effects](design.md#material-and-responsive-design-goals) for platform support.

Number shortcuts appear beside the first ten results. **Alt+1** through **Alt+9** activate
the first nine results and **Alt+0** activates the tenth. Hover over a file to see its full path.
Right-click an application or file, or press **Tab** or **Shift+F10** in the search field to see
actions for the selection. Use **↑/↓** and **Enter** inside the menu, and **Esc** to return.
Actions include browser profiles, new instances, window switching, folder/path operations, favorites, editing, and removal where applicable.
Windows executable entries also offer an explicit administrator launch.

Open **Search options** (the three dots beside the field) to show **Search scope and filters**,
review attachments or open **Running**. Choose **Open Fora.Deck** to continue the search in the
library. **Esc** or the global shortcut dismisses quick search.

| Default shortcut | Action |
| --- | --- |
| Ctrl+Alt+Space | Open quick search. |
| Ctrl+Alt+Shift+Space | Open the full library. |
| Ctrl+K | Focus search inside the library. |
| Enter | Open the selected file, launch the selected app or switch to its window. |
| F3 | Open or close a [file preview](search-results.md#check-the-result). |
| Ctrl+C | Copy selected query text, or copy the selected file when no text is selected. |
| Ctrl+Enter | Launch a new instance. |
| Alt+Enter | Open the selected application's folder. |
| Ctrl+Shift+C | Copy the selected application's path. |
| Delete | Remove the selected catalog entry after confirmation; files remain on disk. |

Change or clear bindings in **Settings → Keyboard shortcuts**. Both Enter keys are supported; text editing keys keep their usual meaning
inside text fields. Escape clears library search and cannot be reassigned. Duplicate bindings are rejected when saving.
Built-in global shortcuts require Fora.Deck to be running; Wayland starts with unassigned global bindings.

Assign a global hotkey in the application editor. Review assignments in **Settings → Keyboard shortcuts → Applications**.
For a system shortcut, copy the persistent-ID command `foradeck --launch-id ID` from
**Edit application → More options → Launch settings**.
Removing the application from the library removes its assignment. Complete profile backups retain assignments.

## File search and My files

File search starts **Off**. Choose **Find a file** or **Connect a folder** to search one folder
and its subfolders. Choose whether to read document text and recognize text in images. Both start off
in this dialog. Changing folders clears the choices. Replacing a previous scope requires confirmation.
For several folders use **Settings → File search**.

The main **Applications / Files** switch changes the workspace. In quick search,
**Search options → Search scope and filters** lets you narrow the results for this session.
See [Results and previews](search-results.md) for combined search and file actions.
Selecting a file in the list, cards or **My files** shows its type, size, modification date, tags and path in the details pane.
**Opens with** identifies the system's default application, with its icon when available; an unresolved association is shown explicitly.
Use **Open**, **Open folder** or **Copy path** in the pane. On narrower windows, **Details** opens the same information in a dialog.
The inspector collapses when there is no selection. When the sidebar has no tags, its tag search stays hidden.
In file search, the **Favorites only** star filters starred files. Sidebar tags filter the selected
result type. Opening Running, Workspaces or My files returns library search to applications. Disabling file search hides the switch.
The main Files workspace shows indexed files for an empty query. Empty quick search can show
[recent files](file-search.md#open-recent-files). Use **Save search** to create a [smart folder](organizer.md).
In **Settings → File search**, choose how many indexed results to show in the **Files** tab. The default is 200.
Choose 50, 100, 200, 500 or 1000, or enter a custom limit from 1 to 5000.
Switching between applications and files uses a brief fade and slide, respecting disabled interface/system animations.
Overview, the file list, cards and quick search load icons in the background. Images show small previews when their format
is supported by Qt or the Windows thumbnail provider. Other files use their associated application's icon on Windows
(or its Shell file icon for packaged applications), and the system file-type icon on Linux. Unavailable icons/previews
use the generic file symbol.

For filename searches, the default **Recommended** order groups extensions alphabetically (ignoring case), with the newest additions
first inside each group. Empty quick search puts favorites ahead of recent items.
Choose **By extension** or **By date added** in the sort menu. The extension stays in the filename.
Name, recent opens, favorites and tag sorting remain available. An explicit saved sort choice is retained.
The added date records first discovery in the index, or the first save to My files. Refreshing the index preserves it.
For an older index, the last recorded scan date is used because its original discovery date was not stored.
Unindexed files have no added date; rebuilding the index starts these dates again.

Click a file's star or use its context menu to change its favorite status. **Edit tags** accepts comma-separated tags;
`#tag` includes a tag and `-#tag` excludes it, including alongside filename masks and extension filters.
File favorites and tags are saved in the profile and included in complete profile backups.
**Save to My files** remains a separate action; removing a favorite does not remove a saved file.
Use the filter in **My files → Saved** to find a link by file name or folder. It only filters the
saved list and works even when file indexing is off.

If a saved link has no recorded drive, Fora.Deck asks before opening it. Confirm only when the file and
drive match the original. A different drive at a known location cannot replace the saved one automatically.
On Linux, if the drive has only a session identifier, the confirmation lasts until Fora.Deck closes.
If the drive cannot be identified at all, confirmation applies once. Open an unverified link locally before
requesting it through the assistant.

Search supports filenames, layout correction, typo suggestions, and extension filters such as `.pdf` or `report.pdf`.
Filename masks use `*` for any number of characters and `?` for one: `*.pdf`, `report-??.txt`.
Other mask characters are literal. Matching files show their folder to distinguish identical names.
Relevance selects the bounded set of matches before the chosen display order is applied. Favorites, saved files
and opening history break ties in the default order; their dedicated sort modes can give them higher priority.

In **Settings → File search**, select a mode and choose **Save**:

- **Off** stops indexing and automatic refreshes.
- **Selected folders only** checks folders you add here and under Smart search, including subfolders.
  This mode starts with filename search unless you authorize reading contents.
- **Basic** indexes Desktop, Documents and Downloads recursively. Other accessible local drives are checked at their root
  and one directory level below it (`max-depth=1`).
- **Full (not recommended)** checks all accessible local drives recursively, including system, hidden and build folders.
  This can take a long time.
- **Folders to search recursively** lets you add folders to any enabled mode.
- **Excluded folders and files** are checked after selecting the scope. Exclusions always win, including inside additional folders;
  excluding a folder prunes its whole subtree. They also hide matching saved paths from indexed search without deleting saved entries.

The index stores paths and metadata locally and survives restart. At startup Fora.Deck checks existing links
in the background and reuses unchanged content. Missing files are removed only when their original directory
can be checked on the same volume. Offline drives retain their cached records. A [folder watcher](file-search.md#how-updates-work) checks new
and changed files in selected folders between full scans. A scheduled scan runs roughly every six hours. Changing scope builds the newly selected index.
**Refresh file index** bypasses the interval manually. Apply settings before using it.
Expand **File index diagnostics** under **Search updates** to see each source's last attempt, last complete scan and unavailable folders
(up to 200 paths displayed per source). These records survive restart. A partial or interrupted scan does not
advance the last complete scan time; a refresh warning means an empty result is not proof that a file is absent.
While file search is enabled, a background check runs about every 30 seconds when no scan is active.
When an unavailable source returns on the recorded local volume, only that source is scanned; newly mounted
local drives are scanned to the depth selected by Basic/Full mode. Other sources and their timestamps are retained.
This recovery runs independently of the folder watcher. Whole drives use scheduled and manual scans.
An unrelated volume at the same mount path remains unavailable until a manual refresh explicitly indexes it.
On Linux, source identity uses the filesystem UUID and subvolume where exposed by the system.
Without an exposed UUID, cached deletions are kept conservatively and source identity is limited to the current boot;
use a manual refresh after reboot if the source is reported unavailable.
Indexing and querying use separate background workers: the rest of the application and searches remain available.
The current results stay visible during the scan. When it finishes, the open file search updates automatically.
You do not need to type the query again.

Supported formats include documents, spreadsheets, images, design files, and media. Unsupported, hidden, temporary and executable
files remain excluded. Directory traversal does not follow symbolic links or Windows reparse points; unavailable locations and
virtual/network filesystems are skipped. Only [smart search](#smart-search) reads document text for its local index.

Right-click a result, or use Shift+F10, to open it, open its folder, copy its path, or **Save to My files**.
Use **Add** to choose or drop documents. Review the list in the **My files** draft, remove unwanted selections
and confirm with **Add**. The form reports duplicates and unavailable or excluded files.
The collection stores links to the original files, including files outside the indexed folders.
The **My files → Saved** tab retains saved paths after restart, independently of the index's folder scope.
Removing a saved entry keeps the file on disk. Unavailable saved files are marked accordingly.
Indexed matches from unavailable sources are also retained and marked **Source or file unavailable**;
they cannot be opened until a subsequent query finds them available again. A scan only removes missing
cached files after completely reading their parent directory on the recorded local volume. Unreadable
or disconnected locations retain their cached matches. Changing indexing scope still removes ordinary
cached entries outside that scope; saved paths are retained.
Use **Settings → Library → Clear usage history** to clear application and file usage counts and recent launch history.

### Smart search

Search for words in a document or describe a photo or video scene in English or Russian.
Use **Settings → Smart search** to check recognition languages, current sources and indexing progress.

1. Choose **Search file contents**. Basic and Full modes follow the active file search scope by default.
   Full can include indexed files across all local drives. To limit analysis, choose **Limit to selected folders**,
   add folders and save. On a clean profile saving your first authorized folder turns on **Selected folders only**.
   If a previous profile has inactive file search paths, review them first. File search exclusions still apply.
   Saving a link in **My files** alone does not grant content access.
   If a second window changes folder permissions, review the updated settings before saving again.
   After [moving a portable profile](profile.md), review its content permissions in the new location.
2. Documents are indexed after the filename scan. For descriptions or transcripts, open
   [Manage models](#local-models) and choose a package. Searching document text needs no model.
3. Check **Content index** for progress. To request a full scan, use **Settings → File search → Refresh file index**.
   Select **Files** in the library, or choose **Search options → Search scope and filters → Files**
   in quick search. Try `lemon orchard .pdf`,
   `dog with a balloon .mp4`, `самолет фото` or `собака с воздушным шариком .jpg #party`.
   Put `photo`, `фото`, `video` or `видео` before or after a description to narrow the visual matches.
   Enclose document text in double quotes to search for consecutive words in order.
4. **Everywhere** combines names and contents. **By content** restricts descriptions and text to indexed content.
   **By name** uses filename search. Both windows also have filters for photos, video scenes, documents,
   recognized text and speech. Enable the corresponding source in **Smart search** before filtering by it.
   With an explicit content source, masks and date filters use indexed items from that source.
   Absolute paths keep their separate folder-browsing behavior.

| Source | What you can find |
| --- | --- |
| Documents | Words and word prefixes in TXT, Markdown, CSV, TSV, SRT, VTT, basic RTF, DOCX, PPTX, XLSX, ODT, ODP, ODS, ODG, EPUB and PDFs with a text layer. The excerpt identifies the first matching page, paragraph or extracted line. Use **Copy excerpt** from the result menu. |
| Photos | Visual descriptions in JPEG, PNG, GIF, BMP, WebP, TIFF, HEIC, HEIF and AVIF when the relevant Qt image decoder is available. Animated images use the first frame. Use **Find similar** on an indexed photo, or choose a local sample without adding its folder. In the library, click the image button in the search field. In quick search, use **Search options → Choose sample image**. Choose **Remove sample image** to return to the previous query. |
| Videos | Scenes in MP4, MKV, MOV, M4V, AVI, WebM, WMV, MPG, MPEG, M2TS, FLV, OGV and 3GP when the installed FFmpeg supports the codecs. The library lists up to three moments per video. Quick search shows the strongest one. Use the preview to inspect matching frames. **Copy time** copies the timestamp. FFplay enables **Play from**. **Open** still uses your default player. |
| Text in images | Turn on **Text in images (OCR)** to read screenshots locally. This works independently of photo descriptions, using Windows OCR or a system installation of Tesseract with English or Russian language data. |
| Speech | Turn on **Speech in audio and video** and choose a local multilingual Whisper model for whisper-cli. Requires FFmpeg and whisper-cli on PATH. The engine processes the preferred audio track in videos and in MP3, WAV, FLAC, OGG, OPUS, M4A and AAC files. Speech playback starts up to one second before the match. |

OCR and speech are optional and off by default. Recognized text is stored in the profile.
The video decoder samples about every five seconds and at scene changes, skips similar consecutive frames
and limits each pass to 1,440 sampled frames. Pausing saves completed frame vectors for the current video.
FFprobe improves seeking in files with nonzero start times. Short scenes may be missed and
similar scenes can produce false matches. The first visual query loads the text encoder and may take a few seconds.
Scanned pages without text, protected files and older binary Office
formats are skipped. The content index uses an allowlist that excludes source files, executables, libraries and
unknown binaries. Plain text must be UTF-8 or Unicode with a byte-order mark. Large files may be skipped
(8 MiB for plain text and RTF, 64 MiB for other documents or images, 40 megapixels per image,
512 PDF pages and about two million characters per document).

Files and queries stay on the computer. **Pause indexing** keeps existing results available.
Background indexing is the default. Choose **Manually** and resume for one pass, or on Windows
choose **After 5 minutes of inactivity**. You can pause while selected catalog applications are running.
A manual pause remains in effect when the last application closes.

**Background load** controls how much work is scheduled between files and media blocks.
**Automatic** slows down during games, on battery and under pressure. **Economy** and
**Balanced** aim for ceilings of 5% and 20% of total CPU capacity. **Performance** can use
more spare capacity. **Custom** sets CPU, memory, disk, GPU and video memory targets.
Analysis currently runs on the CPU. The graphics settings are retained for compatible engines.
These are targets, so a single task can temporarily exceed them.

**Indexing activity → Speed up this run** asks for more capacity until the current pass ends.
It respects pauses, the selected schedule, custom limits, battery status and free memory.
Filename updates and interactive search remain available during analysis pauses.
The usage line includes Fora.Deck and its active workers. I/O includes process reads and
writes on Windows and storage traffic on Linux. An em dash means a measurement is unavailable.
Missing readings limit the speed increase. No load history is saved by this control.
The default index budget is 4 GiB. The limit is checked between files, so the final file and database
journals can temporarily exceed it. The model is accounted for separately.
Turning off a source hides its matches. Document text and visual vectors can remain on disk for reuse.
**Clear content index** deletes the derived text and vectors and pauses indexing until you resume.
Uncheck **Search file contents** and save to stop analysis and hide content matches. The selected folders
are still available for filename searches. **Manage models → Remove** frees space separately. These actions leave
original files, tags and favorites intact. See [profile storage](profile.md#storage-modes).

### Local models

Open **Settings → Smart search → Manage models**. Inspecting this PC and enabling file search
do not download weights. Choosing a model takes effect immediately. Enabling a source and
giving it access to folders are separate settings.

- **Pictures and frames** uses [SigLIP 2 Base 224](https://huggingface.co/onnx-community/siglip2-base-patch16-224-ONNX)
  for descriptions and visual similarity. The download includes the tokenizer and both CPU
  encoders. Add [FFmpeg](https://ffmpeg.org/download.html) to PATH for video frames.
- **Speech in audio and video** offers multilingual [Whisper](https://huggingface.co/ggerganov/whisper.cpp)
  Tiny, Base and Small when FFmpeg and [whisper-cli](https://github.com/ggml-org/whisper.cpp) are available.
  Restart after installing the tools. You can also use **Choose file…** to attach a local GGML
  model. Fora.Deck checks its structure. Only choose an external file from a source you trust.
- **Text meaning** and **Speakers** explain the unavailable capabilities in this build.
  Document text search and speech transcription work independently of these categories.

**PC details** shows the available CPU and graphics information. Current packages use the CPU.
The RAM budget is a planning estimate with a separate system reserve. **Measurements** shows
whether a comparable speed, quality or peak memory measurement exists. The app only recommends
a compatible model when comparable measurements support the choice. **Refresh** repeats the
local resource check.

Review the required disk space and confirm **Download and use**. Follow progress here or in
**Indexing activity**. A retry rechecks completed files and starts any interrupted file again.
The previous selection stays active until the entire package passes verification and a local
compatibility check. **Use** or **Switch** selects a previously installed package.

**Remove** shows the affected capability and the space used by managed files. The app waits
for active sessions before removing them. **Detach** forgets an external model and leaves
the original file in place. These actions do not delete the media you searched.

## Calculator and folder browsing

Enter arithmetic such as `2+3*4`, `sqrt(81)`, `√(16)`, `2^8`, `2**8`, or `(12+6)/3`.
Enter copies the result. Operators include `+ - * / % ^`; powers associate to the right.
Division by zero, non-real results, and incomplete expressions do not produce a number.

With **Files** selected, both search surfaces accept absolute folder paths, `~/`, `%USERPROFILE%`, and `$HOME/`.
Folder browsing requires an enabled file-search mode. Results show direct children, including hidden entries;
a partial final filename filters that folder. Enter on a folder browses it; Enter on a file opens its system handler.
Folder results include working files and folders; applications remain in application search.
Directory reads run in the background, but slow disks or network shares can delay results.

## Workspaces

Open **Workspaces** and choose **New workspace**. Enter a name and use the resource buttons
to add up to 32 resources, including library applications, files, folders, HTTP(S) links and browser sets.
Use **Icon** beside the name to choose a symbol and color. The editor previews your choice until you save.
Right-click a saved workspace to change its icon or color immediately, or choose **Reset** to restore the
default. Your choice follows the workspace when you rename it and appears in quick search.
Use **Application** to search the library.
Drag items or use **Move up** and **Move down** to set launch order. Clear an item's checkbox to skip it during
runs. Use **Launch and window options** to choose a supported browser profile or set a window position.

Fora.Deck sends launch requests in order without a fixed pause between them. To open selected resources
only once a client connects, [record a connection check](automation.md).
An optional [AI connection](assistant.md) can explain a completed report or propose a change.
If you used launch scenarios in an earlier version, see [what moves to Workspaces](profile.md#upgrading-launch-scenarios).

In quick search, enter `@` to list workspaces or type a name after it, for example `@fora`. Select a result
and press **Enter** to run it and see its progress in Workspaces.
With no saved workspaces, press **Enter** on **New workspace** to open the editor. An empty library still
supports files, folders and links. **Add file to library** in the application picker lets you add an executable.

On Windows or a compatible local X11 session, choose **Capture open windows**. Fora.Deck preselects one window per
unambiguously matched library application. If several launch entries share that executable, choose the one to use.
For windows without a match, **Add file to library** opens the application editor with the detected executable path.
The saved application is selected in the workspace preview. **Choose application** selects an existing library entry
without copying the position of the detected window. The preview fits the visible rows and controls within the
monitor's available area. Scroll the list when it exceeds that area.

Select **Review workspace** to name the workspace and add other resources before saving. **Back to windows** keeps
your draft, including the name, edits, resource order and manual additions. The draft lasts until you save or close
the capture dialog. **Create manually** works without selecting any windows. For several windows of one browser,
choose a separate tab snapshot for each. Additional windows without tab sets request a new instance. Check which
project each entry will open. An application can redirect a launch to an existing instance.

Use **Restore window placement** to choose a screen and preview a centered, left, right or maximized
window. Choose **Custom size and position** for fine adjustments. Placement uses fractions of the monitor's
usable area. When a saved monitor is disconnected, Fora.Deck tries the primary monitor.

When capture finds one window and one tab snapshot for a browser, it selects that snapshot automatically.
Check **Without tabs** to keep just the application. Clear it to restore your tab selection.
With several windows or snapshots, choose the snapshot under each window and check the tabs to reopen.
The choices show the source and profile when known. Fora.Deck can read the last saved session without an extension
when Firefox, Chrome, Edge, Brave, Opera or Opera GX keeps a readable session file in a detected profile.
Recently opened, changed or closed tabs may differ from that snapshot. On Windows, Chromium-based browsers
can lock this file while running.

In Chrome, Edge, Brave, Opera and Opera GX, **Read live tabs** uses the browser's local DevTools connection.
Enable remote debugging in the browser and approve the connection if prompted. Fora.Deck reads web tabs from the
default browser context reported by that connection. If the browser uses a separate data directory, choose
its `DevToolsActivePort` file in the connection dialog. For Opera and Opera GX, start the browser with
`--remote-debugging-port=0` and select the file from its data directory.

Fora.Deck shows the tab's favicon when the browser supplies an embedded image or has a usable image in its local cache.
Tabs with only a web address for the favicon, or with an unusable image, show the standard web icon.
Check the window and the tabs you want to reopen. Clearing a window keeps its tab choices available if you check it again.
The workspace saves selected HTTP(S) links in the preview order, along with any captured window placement.

Select a saved workspace and choose **Run workspace**. Fora.Deck checks the resources and starts automatically.
If a resource is missing or several windows qualify for reuse, Fora.Deck skips that resource and explains
why in the report. [Recorded actions](automation.md) still require your approval.

To request a fresh launch, edit the application resource, open **Launch and window options** and clear
**Reuse existing window when identity is verified**. A browser set always requests a fresh launch, even
when the browser is running. Disable the set before running if you want to avoid reopening its tabs.

**Last run** shows the latest launch across all workspaces and the percentage of enabled resources launched. Each browser set
counts as one resource. With two of four resources launched, the bar shows 50% even if the run has ended.

- **Launched** counts successful launch requests and reused windows. Reviewing the position of an
  already launched window leaves this count unchanged. A regular browser set counts as launched
  once all its requested addresses are verified.
- **Waiting** includes resources currently opening or awaiting verification. **Queued** resources
  have yet to start.
- **Launch failed** includes resources that could not launch or had to be skipped. **Not verified** and
  **Cancelled** appear separately when applicable.

The report stays visible when you select a different workspace.
**Cancel run** stops pending work, including late tab checks, and leaves opened applications running.

**Open request accepted** means the system accepted the request. Opening a file, folder or link can
still fail. A browser added as an **Application** can open a link in an existing window. Use a
**Browser set** to check the requested addresses separately.
Drag the right edge of **Resource**, **Status** or **Details** to resize that column in the report.
For a regular browser set, **Checking tabs** waits in the background for a fresh local session snapshot.
**Addresses: 2/3** means two of three requested addresses were verified in one new window. A redirect can change
the third address before the snapshot is written. **Tabs not verified** means there was insufficient evidence.
**Position not verified** concerns the saved window position. Private tabs are not checked.

Select a row in **Last run** to **Edit resource** in its original workspace. **Retry resource**
runs just that step when it is safe to do so. The step must be unchanged, skipped, refused or cancelled without
an outstanding launch. Workspaces with readiness conditions require a full run. If a session snapshot timed out,
**Verify tabs again** checks the same launch without opening or moving windows.

Wayland supports manual workspaces and launching resources. Windows and X11 support capture, reuse and placement
when the window owner and geometry can be verified. Browser URLs and profiles are explicit launch inputs.
The operating system and each application manage the contents of opened windows.

**Duplicate** opens an editable copy. **Delete** removes the workspace and its layout from the profile.
Complete backups include workspaces. **Export run diagnostics** writes the last run's status, counts and timing to a
JSON file you choose. See the [support and pilot matrix](workspaces.md).

### Browser sets

Choose **Browser set** in the workspace editor. Select a library browser, its window mode and a launch profile if
available. Paste one HTTP(S) address per line in launch order. A set can hold up to 64 links, subject to the
browser command length. Firefox supports one link in a private set. Use a browser entry without custom launch arguments.

Use **From browser** and choose **Read saved tabs** or **Read live tabs**, depending on the browser.
The preview opens the newest available browser window from that source. Select the links, add them to the set
and save the workspace. **Run workspace** opens those links through
the browser's normal launch command without an extension. This workflow also works on Wayland.

For a regular browser set, **Last run** can change from **Checking tabs** to **Addresses: 2/2** after the browser
saves a fresh snapshot with both requested links in one new window. If two windows were already open, the
new one need not be active or last in the list. Other resources do not wait for the snapshot. When a running
browser opens the new window, Fora.Deck may apply the saved position after it verifies the tabs and window.
See [browser launch verification](workspaces.md#browser-launch-verification) for the limits of this check.

Private tabs and non-web addresses are excluded from browser import. You can select a launch profile
separately when saving the set.

An opt-in build with the browser extension also offers **Connect to browser** in the editor or **Use browser
extension** in window capture. Use the installed package or development build for the extension integration.
AppImage uses saved sessions and local DevTools. See [browser setup and verification](workspaces.md#browser-set-import).

## Linux setup

The DEB targets Debian 13 x86_64 and installs system dependencies. Install the downloaded package with `sudo apt install ./<package>.deb`,
replacing the placeholder with its filename. The AppImage includes Qt but still needs a compatible x86_64 Linux system;
the public baseline is Debian 13, Qt 6.8.2, and glibc 2.41. Mark it executable with `chmod +x <package>.AppImage`, then run it.
See [profile storage](profile.md#storage-modes) before moving or replacing an AppImage.

On Wayland, configure a binding in Fora.Deck to request permission through the GlobalShortcuts portal,
or add a system shortcut running `foradeck --overlay`. Use the full executable or AppImage path when it is not on PATH.
`foradeck` opens the full library; both commands also address an already running instance using the same profile.

| Desktop | Where to add a system shortcut |
| --- | --- |
| KDE Plasma | System Settings → Keyboard → Shortcuts → Add New → Command or Script. |
| GNOME | Settings → Keyboard → View and Customize Shortcuts → Custom Shortcuts. |
| Xfce/X11 | Settings → Keyboard → Application Shortcuts. |

Desktop labels can vary. Portal registration needs a compatible desktop backend and user approval; a refused binding can remain saved but inactive.
Clear or replace it to request another binding. A notification explains registration failures or lost sessions.
The desktop may request approval again on the first run with the new stable shortcut IDs.
X11 uses native hotkeys. Wayland activation and fullscreen stacking follow compositor policy; if activation is refused, click the search field
or use a system shortcut. See the [verification guide](testing.md) for desktop checks that need a real interactive session.
