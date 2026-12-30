# Find a new file

## Choose where to search

File search starts off. Choose **Connect a folder** to [search screenshots](attachments.md#find-and-attach-a-screenshot).
To manage multiple folders, go to **Settings → File search**, select **Selected folders only**,
add folders under **Folders to search recursively** and save.
This mode searches the chosen folders and the folders approved under **Smart search**.
It does not add other drives, Desktop, Documents or Downloads automatically. Exclusions
apply to the whole subtree. An individually saved file outside this selection stays in
**My files**.

The name can appear before its text is ready. To search words inside a screenshot,
enable OCR in **Smart search** and check the available languages. OCR uses the available
system engine or Tesseract. It works without the visual search model. If analysis is paused
or a language is unavailable, try the name, extension or date.

## Optional Windows acceleration

Windows builds with NTFS acceleration can use **Fora.Service** to find changes on local
drives. Ordinary scans work without it. When a verified installer is included,
the first time you enable file search or open the drive analyzer, you can choose
**Install Fora.Service**, **Continue without acceleration** or **Don’t ask again**.
The last choice applies to both prompts in this profile. Signing in to Windows or
starting Fora.Deck in the tray never requests installation.

**Settings → File search → Fora.Service** shows the current status and any available
installation, update or removal actions. Windows can ask for administrator approval
when you choose one of those actions. The service is shared by accounts on the
computer. It starts on demand and stops after the last request has been idle for
90 seconds. Opening Settings leaves an idle service stopped. **Check status** starts
the installed service on demand and checks the connection without reinstalling it.
Use **Update Fora.Service** to replace the installed service in one step. The service briefly
stops for all accounts. A [development build](building.md#windows-service-in-development-builds)
can offer this action for a different verified package with the same version number.
After installation or an update, an active file search refreshes its index in the
background to start following changes. You can keep searching during the refresh.
Removing the service switches all profiles to regular scans.

The service works with file metadata. It grants no additional folder access and does
not enable content search. You can still change folder permissions and pause content
analysis independently. Linux uses the regular scanner and folder watches.

## Locate source files and archives

Type part of a name, `*.cpp`, `*.h` or `*.zip` in either search box. Use a dot to filter
by a source or archive extension. For example, `go` can find `goals.pdf` and `.go` selects Go
source files. Existing shortcuts such as `PDF` still work.

With document text search enabled, `foo_bar.cpp` can also find a document that mentions
that filename. A separate `.cpp` or the mask `*.cpp` still restricts results to source files.

Select a source file, folder or archive in the index and press **Enter** to show it in
the system file manager. **Tab** from the search field opens actions for the name,
including **Copy path**, favorites and tags. These results do not grant permission to
read the contents, run a script, extract an archive or attach it. Empty searches
continue to list files only. When browsing a direct path, folders still navigate
within the search field. Extra name-only formats appear within connected locations.

## Move the search indexes

Open **Settings → Local data → Search indexes** and choose **Move indexes**.
Select a writable folder on a local drive. Keep both drives connected and allow
room for a second copy. Search pauses while Fora.Deck copies and checks both
databases. The location changes only after verification. If the drive is missing,
reconnect it and select **Retry**. If the drive is no longer available, choose
**Rebuild in profile** to start a new cache locally. The disconnected drive stays
untouched. Each profile has its own search folder.

The limit in **Smart search** applies to content. SQLite can reuse space inside
the database without shrinking the file. The name index, model files and drive
history are listed separately. Moving indexes leaves the original files, models,
history and profile in place. A profile backup does not include these caches.

## Follow indexing activity

Choose **Library actions** (…) → **Indexing activity**, or use the button below the
file results. The same panel is available from **Overview**, **File search** and **Smart search**.
**Queue** separates files still being written from items waiting for analysis.
Select a file to see its path and processing stage. **Process next** gives it
priority without interrupting the current file. **Retry** resubmits a failed
item. Pausing analysis leaves name searches and folder monitoring available.
Closing this window keeps the queue running.

**Folders** shows the last attempt and last complete check for the selected
location. Use **Check folder** to refresh that location only. If a volume
is missing, reconnect it before checking again.

## Open recent files

Open [quick search](usage.md#quick-search-and-keyboard-shortcuts) with the input empty.
Favorites appear first. To see just files, choose **Search options → Search scope and filters → Files**.
Recent files include available files saved, changed or first noticed during live updates
and files opened through Fora.Deck. The initial scan uses each file's modification time
so importing a large old folder does not move it all to the front. Files discovered in
hidden subfolders are omitted unless you saved the file individually or chose its folder
as a search root.

- **Hide folders from recent files** in **Settings → File search** keeps those folders and
  their descendants out of the empty search, including individually saved files. This
  includes the resolved target of a folder link when available. An explicit search can
  still find the files.
  Use **Excluded folders and files** to leave them out of the index instead.
- **Clear recent items** hides earlier activity. Favorites remain visible. A later change or
  opening can bring an item back. This keeps the original files, saved links, index and
  usage counters intact.

## Combine a date and a file type

| Query | Meaning |
| --- | --- |
| `PDF вчера` or `PDF yesterday` | PDF files modified on the previous calendar day |
| `скриншоты за 20 минут` | Images modified in the last 20 minutes. The image type alone cannot distinguish screenshots from photographs. |
| `added in the last 20 minutes` | Files first added to the index during that interval |
| `открытые на прошлой неделе txt` | Text files last opened through Fora.Deck in the previous Monday to Sunday week |
| `invoice .pdf in October` or `счёт .pdf за октябрь` | Matching PDFs modified in the most recent October, including the current one |
| `*.pdf за октябрь 2024 года` | PDFs modified in October 2024 |
| `TXT yesterday "Order #452" #work` | Text files tagged `work`, modified yesterday and containing the exact phrase `Order #452` |

Dates use local calendar boundaries. Without a qualifier, the date applies to the
modification time reported by the filesystem. Use **added** or **добавленные** for first
indexing, and **opened** or **открытые** for the last known opening. A file can be copied
with its original modification date. A background scan never counts as opening a file.
The opening filter uses the latest recorded opening, without tracking a complete log or
openings from other apps. In quoted document text, date words and characters such as `#`, `*` and `?`
are literal. A filename mask such as `PDF report-??.txt` keeps its full pattern when you add a date.

## Search in your own words

The file search field understands common requests in English and Russian. A local
parser shows the conditions below the field. Hover over one to see which words it
came from, or select **×** to remove it. Quotes protect literal text, including
dates and tags. For example, search for `"вчера"` to find the word in a name.
A month name on its own, such as `май`, stays a search term.

| Try typing | How the search works |
| --- | --- |
| `Найди все видео больше пяти гигабайт` | Videos larger than 5 GB, the same as `video: size:>5GB` |
| `Документы, которые я изменял вчера` | Documents modified yesterday. The timestamp does not identify who edited them. |
| `Фотографии за декабрь` | Images modified in the most recent December, including the current month in December |
| `Все архивы старше года` | Archives modified before the start of the corresponding day a year ago |
| `Видео за последний месяц, где мы обсуждали экзамены` | Videos from the past month, with `мы обсуждали экзамены` as the remaining search phrase |
| `Videos larger than 5 GB from last week` | Videos over 5 GB from the previous Monday through Sunday |

**Past month** (`за последний месяц`) runs from the same local time one month
ago through now. **Last month** (`за прошлый месяц`) covers the previous calendar
month. Smart folders keep the wording and recalculate relative dates when opened.
File names are searched locally. Finding words spoken in a recording also requires
[smart search](usage.md#smart-search) and a transcript for that recording.
Recognizing a request needs no model download, account or network connection.

## Combine file filters

In the library, choose **Files → Filters**. In quick search, open
**Search options → Search scope and filters**, then choose **Filters** under **All** or **Files**.
Choose a type, extensions, size, date or folder and check the query at the bottom before
applying it. Remove a condition with **×** or choose **Reset filters**
to keep just the search text. The button next to the first conditions opens the rest.
When a suggestion appears, click it or press **Ctrl+Space** to complete only the current word.
**Tab** still opens result actions.

| Try typing | Matches |
| --- | --- |
| `video: size:>5GB` | Videos larger than five billion bytes |
| `size:100MB..1GiB` | 100,000,000 through 1,073,741,824 bytes, including both ends |
| `ext:cpp;h` | Either extension, regardless of case |
| `dm:today` or `dc:yesterday` | Modified today or created yesterday. A missing creation date never counts as the date added. |
| `picture:`, `audio:`, `document:`, `archive:` | Files of the specified type |
| `path:"D:\My Games"` | The folder and its descendants within your connected locations |
| `empty:` | Zero-byte files and folders confirmed to have no children |
| `duplicate:` | Independent copies from the [last duplicate check](archives.md#find-duplicates) |
| `(ext:mp4;mkv OR audio:) AND NOT path:"D:\Temp"` | MP4, MKV or audio outside the Temp folder |
| `video: size:>500MB поездка на море` | Larger videos matching a name or an available smart search source |

Use **MB** and **GB** for decimal units, **MiB** and **GiB** for powers of two. Size comparisons
accept `<`, `<=`, `>`, `>=`, `=` and inclusive ranges. Dates also accept `YYYY-MM-DD` and use the local
calendar. A folder filter never connects a new folder. Enter a direct path by itself to browse it.

Parentheses group conditions. **NOT** binds first, then **AND**, then **OR**. Adjacent filters act
like **AND**. A graphical filter applies to the whole expression. Quotes protect literal words
such as `"Order #452"`. Use `#work` to include a tag or `-#draft` to exclude it. Unknown metadata
cannot satisfy a negative condition. Shorten a query if it needs more than 128 tokens, 16 nested
groups or 16 expanded alternatives.

**Find duplicates…** opens the comparison workflow. Choose a connected folder and confirm the
check there. Searching does not compare contents. Both files must still be in the search scope
and have the same revisions as during the check. Hard links are excluded. Changing the search
configuration or closing the app clears this evidence.

## How updates work

Fora.Deck watches the selected folders and their subfolders. **Basic** also watches the
standard Desktop, Documents and Downloads folders. Whole drives retain their scheduled
scans. On supported local NTFS drives, a compatible **Fora.Service** also follows
changes between scans. File search and disk measurements have independent access
scopes. [One-time measurements](storage.md#follow-a-measurement) work without an active journal
and never advance a file search position. If Windows has discarded earlier records,
the journal changes or the service stops responding, Fora.Deck checks the affected
location with the regular scanner. It never creates or reconfigures a system journal.

A write to a watched file triggers a background check of that file. Creating, removing
or renaming an entry also checks the affected folder. The watcher skips temporary download
names and waits for stable metadata for at least 450 ms. Audio and video need a longer
quiet period (2.5 seconds). On Windows, an open writer also postpones delivery.
A writer can pause longer than that, so a later write triggers another check. If a file
cannot be opened, the watcher retries with increasing delays. An unavailable folder or a
missing drive is insufficient evidence of deletion. Pausing content analysis still allows
names to update. New contents wait until analysis can resume.

The local queue keeps separate work for document text, visuals, OCR and speech. New
arrivals do not restart another recording. After an interruption, completed blocks
stay searchable while unfinished work resumes. Changing the file invalidates its old
results even if the replacement has the same size. Repeated decoder errors stop
automatic retries for that version.

Automatic content analysis waits for the watcher to confirm a new revision, even if a
change to another file starts an indexing pass in the meantime. A single manual pass
reads the version currently on disk. If a file is still being written, run another
manual pass when the save finishes.

The selection applies to the folder path on its approved volume. Moving a folder outside the
selection stops updates from that location. If another ordinary folder takes its place on the
same volume, Fora.Deck checks the replacement and its subfolders under the same exclusions.
Links and Windows reparse points cannot redirect the watch. A move of the selected folder itself
can be silent, so Fora.Deck checks the identity of each watched root about every two seconds,
less often on slow storage. This check reads folder metadata without watching the parent folder.

The operating system can merge events or limit the number of watches. On Windows,
Fora.Deck watches a folder tree from its root so that open watches on its descendants
do not block folder moves. On Linux it registers up to 4,096 directories and 4,096
individual files, prioritizing arriving files. Fora.Deck checks watched trees without
a journal at startup and normally once a minute,
backing off to five minutes on slow storage. Use **Refresh file index** to request a full scan. A recent rename, a
busy disk or a temporarily locked file can delay the result.

For developer checks, run `file_manager_test`, `core_test`, `content_search_test` and
`content_formats_test` with [CTest](testing.md#existing-automated-checks). Set
`FORADECK_TEST_LARGE_WATCH=1` for the larger watch fixture and `FORADECK_TEST_OCR=1`
for the OCR integration check on a machine with the required language.
