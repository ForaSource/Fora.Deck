# Measuring disk space

[Documentation index](README.md) · [User guide](usage.md)

## Choose a drive and a folder

Open **Storage** and choose a local drive. The bar shows the drive's occupied capacity. **Refresh**
updates the drive list and the total, used and free space reported by the filesystem. If the measured
folder has moved, been replaced or become unavailable, refreshing clears its results. Measure
again to update the file list and folder sizes. Your account
may have less space available due to quotas or reserved blocks. The system activity graphs measure
memory separately.

Use **Browse…** or enter an absolute folder path and press **Measure**. **Measure drive…** requires
a separate confirmation before scanning the whole drive. You can cancel a measurement in progress.
Opening **Storage** only reads the list of drives, their capacities and the last saved summary.

A measurement reads filesystem metadata for this run. It includes hidden files and locations excluded
from search. It leaves file contents unread and does not change search permissions or add items to
the search index. [**Review files**](storage-cleanup.md) opens a separate review of the measured files.

## Read the breakdown

* **Folders** orders directories by space on disk. Expand a directory to see its largest subfolders
  and the space used by files directly inside it. Each parent total includes its descendants. When
  there are more than 100 direct subfolders, the remaining ones share a row.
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
and timestamps.
**Clear history** removes the saved measurements from the current profile and leaves original files
in place.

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
