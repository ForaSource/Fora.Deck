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

To find the largest folders on a drive, choose **Measure drive…** or select the ring in **Drives**
and confirm the measurement. To measure just one folder, use **Browse…** or enter its absolute path
and press **Measure**. You can cancel a measurement in progress. Opening **Drives** refreshes
the list of drives and their capacities, loads the last saved summary and checks whether any
previously measured folder is still accessible. It does not start a scan.

A measurement reads filesystem metadata for this run. It includes hidden files and locations excluded
from search. It leaves file contents unread and does not change search permissions or add items to
the search index. [**Review files**](storage-cleanup.md) opens a separate review of the measured files.

## Read the breakdown

* **Folders** lists the largest directories first. Each folder's size includes its descendants.
  **Share** shows how much of its parent it occupies. Use the arrow to compare subfolders in
  place, or double-click a folder or press **Enter** to focus on its contents. Use **Up** to
  return to the parent. These steps reuse the same measurement. **Show more folders** reveals
  up to 100 more entries at that level. Files directly inside a folder and its directory data share
  a separate row.
* **File types** groups files by extension. Directory data has its own row. Multiple hard links to one
  file count once, under the first path in name order. Sparse files can occupy far less space than
  their apparent length.
* **Skipped** lists up to 256 paths the survey could not account for, including symbolic links,
  inaccessible paths and other mounted filesystems. A run stops at one million entries or 256 MiB
  of path text. For a partial result, measure a smaller folder.

The unchecked figure covers occupied space outside the measured folder and space the measurement
could not explain. Shared blocks, filesystem metadata, snapshots or simultaneous writes can make
the sum differ from a change in free space. A measurement is an estimate of current allocation.
It cannot predict how much space an operation will free.

## Compare measurements

Select **Save this measurement for comparison** before starting a measurement to keep a local
baseline. The choice applies to one run. The profile keeps up to 32 measurements across all folders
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
