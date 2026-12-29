# Review files before moving them to Trash

[Storage measurements](storage.md) · [Folder protection](archives.md#important-folders-and-removable-drives) · [Documentation](README.md)

## Read the list

Open **My files → Drives**, measure a folder and choose **Review files**. The review uses this measurement
and leaves all files unchecked. Select a row to read its path, space on disk, reasons for review,
modification date and last opening recorded by Fora.Deck. A dash means the date is unknown.
The opening date does not include activity from other applications.

Use the filter to narrow the list. Changing the filter clears the selection.

| Filter | How it works |
| --- | --- |
| Downloads | Files in the system Downloads folder and its subfolders |
| Installers | Recognized package extensions and Windows setup programs identified by name |
| Large files | At least 100 MiB allocated on disk |
| Unchanged files | Last modified at least 180 days before the measurement |

A file can match several filters. The review reads metadata. Names and extensions are clues and
cannot establish ownership, contents or a document's retention period. Check each file yourself.

## Protect important files

Open **My files → Backup and restore → Folder protection**. Cleanup skips the saved original folders and
the folder with copies. To protect any other folder, add it under **Skip during cleanup only** and choose **Save**.
The review also skips file search exclusions, saved or favorite files,
workspace targets, library applications, the current attachment set and the current profile.
It omits recognized system and hidden locations, incomplete downloads, links, common personal
media formats and names indicating final, signed, contractual, personnel or financial materials.
Protect additional folders explicitly when names alone cannot identify important information.

When you save protected folders, Fora.Deck keeps available folder and volume identifiers in the
local profile. A missing or replaced protected folder on the measured drive stops the review.
After a rename, update the path in **Folder protection**. To select a replacement
at the same path, first protect the original at its new location, remove the old entry and save.
Then add the replacement. A disconnected folder with copies on a known different volume does not block
review of unrelated files. Older settings and file search exclusions may have only a path.
Check these paths after a rename, especially when another folder has taken the old name.

The review omits files under directories that changed during enumeration or could only be
read in part. This also applies when the skipped-path list has reached its display limit.
For a stopped scan, a compact tree or a measurement that reaches a
[survey limit](storage.md#read-the-breakdown), measure a smaller folder before reviewing files.
Every directory from the measured root to the file's parent must still allow
listing its contents when you review the selection and immediately before the move.

## Check a copy

Documents, recognized project formats and files listed solely because of age require a verified
copy on an independent drive, including files in Downloads.
Select a row, choose **Check archived copy…** and select the corresponding file inside the folder
saved as **Folder with copies**. The two filenames can differ. The app asks before reading both files byte for byte.
It checks whether the drives are physically separate and repeats the checks before moving the
selected file. An uncertain drive relationship, a second partition on the same drive or a hard
link cannot establish an independent copy. The verified copy stays in place.

On Linux, the folder with copies can be on a local disk mounted at `/run/media/<user>/<volume>`
for the current user. Fora.Deck checks the mount and block device. This exception allows
reading the selected copy only. Files under `/run` are never cleanup candidates.

## Confirm the exact selection

1. Check only the files you have reviewed. A file without a verified copy can be the sole copy.
2. Choose **Review selected files**. The app rechecks the selection and shows each full path,
   reason, space on disk and the total size. If this check fails, the app clears all checkboxes
   and previous copy confirmations, including those hidden by a filter. Check the files again
   before selecting them. Cancel to leave the files in place.
3. Choose **Move to Trash** to confirm this selection. The app repeats the checks before moving
   files. The app resolves protected paths again for each item in case a link now points to
   the selected file. A changed file, link, drive, location or protection setting can stop the operation.
   An unavailable system Trash also stops the operation. Earlier moves in the same batch can
   already have completed. Check the reported count, the original folder and Trash.
4. Moving files to Trash on the same drive usually frees no space immediately. The selected
   allocation estimates what emptying Trash later could release. Filesystem overhead and shared
   blocks affect the result. Compare the amount moved with free space measured immediately before
   and after the operation. The Drives tab also shows the change since the preceding survey.
   Concurrent activity can make free space rise or fall. The app never empties Trash. Use the
   system's restore action to recover a moved file while it remains available there.

On Linux, this uses Qt's system Trash support and checks the file identity at the returned
destination. On Windows, the operation requires a fixed drive,
a recognized Recycle Bin and shell support for recycling the item. There is no permanent deletion
fallback. Avoid moving or renaming the selected files while the system is processing them. A
concurrent rename can interrupt verification after a system operation has already completed.
The automated test `storage_cleanup_test` uses temporary files and a controlled destination
for fault scenarios. A separate Linux subprocess runs the Qt operation in a private temporary
home, verifies the moved file and its restore metadata, and leaves a second unselected file in
place. The dialog tests cancel the native action.
