# Measuring disk space

[Documentation index](README.md) · [User guide](usage.md)

On Windows, [optional NTFS acceleration](file-search.md#optional-windows-acceleration)
can be used for measurements. Choosing a drive to measure does not add it to file search.

## Choose a drive and a folder

Open **My files → Drives** and choose a local drive, or select its chart in **Overview**.
The ring shows the percentage used. Its two segments show used and free space, with the
corresponding sizes and total capacity alongside. Your account may have less space available
due to quotas or reserved blocks. The [Running charts](monitoring.md) measure memory separately.

**Refresh** updates the drive list and space reported by the filesystem. If the measured folder
has moved, been replaced or become unavailable, refreshing clears its results. Measure again to
update the file list and folder sizes.

Selecting a chart in **Overview**, choosing a drive from the list, clicking its ring or pressing
**Scan drive** starts a one-time scan. Selecting another drive stops the current scan first.
Simply opening the **Drives** tab refreshes the list and the last saved summary without scanning
the first drive automatically.

To measure just one folder, use **Browse…** or enter its absolute path and press **Measure**.
Fora.Deck asks for confirmation if that path covers a whole drive. To save a drive measurement,
select the drive, stop any current scan, enable **Save this measurement for comparison**, press
**Scan drive** and confirm. Choosing a drive from the list or Overview never enables saving.

A measurement reads filesystem metadata for this run. It includes hidden files and locations excluded
from search. It leaves file contents unread and does not change search permissions or add items to
the search index. [**Review files**](storage-cleanup.md) opens a separate review of the measured files.

## Follow a measurement

The status shows the current operation and folder. If file indexing is scanning the same area,
the measurement waits for it. Hover over the result summary to see the method and elapsed time, including
any wait for indexing, preparing the tree and comparing or saving history.

On fixed NTFS drives, a one-time measurement can use **Fora.Service** even when the change
journal is inactive. It reads names, file IDs, lengths, dates and allocated space in directory
batches. Sparse and compressed files may require additional checks. When the service is absent
or too old for this operation, **Local NTFS scan** uses the same reader with your account's access.
Fora.Deck never creates or enables a journal.

For a whole drive the app measures the top-level folders independently. A large branch can be
split into smaller requests. If a branch cannot be measured this way, the app can retry it with
a regular scan. A failed transfer does not contribute to the final totals.

The tree fills in while the scan runs. While you click, scroll or navigate with the keyboard,
the rows stay in place until you pause. A drive scan collapses the folder controls to leave more room
for results. The drive list stays visible. Use **Show controls** to choose a folder or change the history
option, then **Hide controls** to return to the compact view. An ellipsis marks a folder still in the queue. The preview
keeps a limited number of rows near the top. Deeper files contribute to the totals even when
their names are not yet shown. Totals can change when the app checks file identities, hard links,
compressed files and skipped locations. **Stop** interrupts the scan. A visible preview stays
available for browsing until you leave the page or change the selection. It cannot be used for
cleanup or saved as a comparison.

## Read the breakdown

* **Files and folders** starts with the largest allocations. Expand a folder and then **[Files · …]**
  to see its direct files. Double-click a folder or press **Enter** to focus on it. Use **Up** to
  go back and **Collapse** to close the open branches. These operations reuse the measurement.
  Select a column heading to sort. **Size** is the length of the files. **Allocated** is the space
  they occupy on disk. Folder counts and sizes include descendants. **Modified** shows the most
  recent modification in the branch. Hover over a row for the full path and exact byte counts.
* **% of parent** compares each item with the enclosing folder, including files inside the
  **[Files · …]** group. Choose **Space on disk**, **Size** or **Files** to change the basis for the
  percentages and bars. Switch from **Automatic** to a fixed unit to compare close values.
* **File types** groups files by extension. Directory data has its own row. Multiple hard links to one
  file count once, under the first path in name order. Sparse files can occupy far less space than
  their apparent length.
* On Windows, an NTFS root listing can supply the size of an in-use system file that cannot be
  opened individually. Such entries are excluded from cleanup. This fallback does not estimate
  allocations for sparse files, compressed files or reparse points.
* **Skipped** lists up to 256 paths the survey could not account for, including symbolic links,
  inaccessible paths and other mounted filesystems. For a restricted path the service may report
  its accessible parent. A **≥** marks a folder total with known gaps.

For a whole drive, **Unaccounted space** is the difference between the drive's reported usage
and the space the scan could explain. Shared blocks, filesystem metadata, snapshots or simultaneous writes can make
the sum differ from a change in free space. A measurement is an estimate of current allocation.
It cannot predict how much space an operation will free.

For large scans the app switches to a compact tree after one million entries or 256 MiB of
path text. It keeps file names and sizes and drops the detailed records needed for cleanup
and history. The tree itself is bounded to five million entries, including up to one million
directories, and 512 MiB of directory paths and file names. A particularly wide directory or
large queue can reach a limit earlier. If the app reports a partial result, measure a smaller folder.

## Compare measurements

Select **Save this measurement for comparison** before starting a measurement to keep a local
baseline. Saving can take longer. On NTFS, the app can use a journal snapshot for this run
and checks hard-link counts for later rename comparisons. An inactive journal still allows
a fresh measurement. The choice applies to one run. The profile keeps up to 32 measurements across all folders
in a separate local history database. This includes paths, file and directory identifiers, sizes
and timestamps. When the database reaches its size limit, older measurements make room for a new
one. If the new measurement alone is too large, the previous history stays intact.
**Clear history** removes the saved measurements from the current profile and leaves original files
in place.

After moving a profile or interrupting the creation of a history file, **Recover history** may
appear in place of **Clear history**. Confirm to keep the previous file separately in the profile
folder under a name starting with `storage-history.sqlite.previous-`. The next measurement you
choose to save starts a new history. Recovery does not import the previous measurements.
Fora.Deck can set aside a zero-length file or a recognized history with a missing or mismatched
owner. Recovery stops if the file changed or exclusive access is unavailable. A database with an
unknown format or version, a link, a damaged file or a pending SQLite journal can make history
unavailable. The **Drives** page reports this separately from an empty history. Close other users
of the profile and choose **Refresh** to check again. You can still measure without saving.

Measure the same folder again to see **Changes**, even if you leave saving off this time. The
comparison requires the same folder path, directory identity and volume identity. When the
filesystem provides the folder creation time, Fora.Deck also checks it to detect a reused
directory identifier. An older measurement without that timestamp can still be used if the
current folder already existed then. On filesystems without a creation time, a reused identifier
can be indistinguishable from the original one. Without a stable filesystem identifier, a reboot
can invalidate a baseline. The first measurement cannot reconstruct earlier history.

When possible, the baseline is the most recent saved measurement at least seven days earlier.
Otherwise the latest earlier measurement is used. Check both timestamps. The table shows up to
three folders with the largest net increases in the files directly inside them. A rename or move
identified within the measured area appears separately. A moved file that grew contributes only its
size change. When an editor saves a replacement file in a renamed folder, the comparison uses
the folder's identity to subtract the original file's space from that folder's total growth.
Skipped paths and uncertain changes are reported separately. If a folder could not
be listed, its contents remain uncertain across a rename when both measurements identify the
folder. Older history without directory identifiers can only track these gaps by path.

The comparison also shows the change in free space across the whole drive. Other programs can affect
this value. Moving a file to the system trash may leave the free space unchanged.
