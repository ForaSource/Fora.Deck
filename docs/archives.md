# Backup and restore

[Documentation](README.md) · [File search](file-search.md) · [Profile recovery](profile.md)

Open **My files → Backup and restore**. If your external drive already holds a collection of photos, choose
**Compare two folders** to see which pictures are missing. To make a new backup you can check and restore
on another computer, choose **Create a backup** and use an empty folder. In a narrow window the tab reads **Backups**.

## Choose a task

| Task | What to select |
| --- | --- |
| [Compare two folders](#compare-and-add-missing-files) | The originals and an ordinary folder where you keep copies. |
| [Find duplicates](#find-duplicates) | One folder to check for identical files. |
| [Create a backup](#make-a-portable-backup-or-transfer) | The originals and an empty destination folder. |
| [Check a backup](#verify-and-restore-without-the-original-computer) | The backup folder containing `Fora.Deck.json`. |
| [Restore files](#verify-and-restore-without-the-original-computer) | The backup folder and an empty folder for the restored files. |
| [Resume a backup](#resume-an-interrupted-backup) | The originals and the incomplete backup folder. |

Use **Ordinary folders** to compare files or find duplicates. For an existing backup under **Fora.Deck backups**,
select the folder containing `Fora.Deck.json`, one level above `Files`. Use **All tasks** to switch tasks.
For a backup of the application catalog and settings, use [Settings → Profile](profile.md) instead.

Choose **Read files for this check** after selecting the folders and options. This allows access to hidden files
as well. Changing a folder, the picture comparison option or the task clears this permission. A check leaves
the files in place. Copying requires separate confirmation. File search, content indexing and activity history
settings stay unchanged. You can run a one-time check without setting up folder protection.

After a check, **Folders and options** shows the paths and permissions again without clearing your selection.
Choose **Check again** to refresh the results for the same folders. **All tasks** closes the report and clears
permission to read the files.

Choose folders on connected local drives. Neither folder should be inside the other. The scanner skips
symbolic links, junctions, special files, inaccessible entries, nested volumes, interrupted staging files and paths
that cannot be copied safely between Windows and Linux. A scan stops after 250,000 entries or 128 MiB of path
data per tree. A partial result covers only the checked part. **Skipped paths…** shows examples.
ZIP, RAR, 7z and similar containers are compared as ordinary files. Their individual members remain unchecked.

## Compare and add missing files

1. Select **Compare two folders**. Choose the originals first, then the folder where you keep copies.
   Leave **Compare pictures visually** on to look for resized or recompressed images. This step uses small
   local color grids and requires no model.
2. Allow reading, then select **Compare folders**. Fora.Deck looks for each original in the second folder,
   even under a different name. **Stop** interrupts the check.
3. Filter by status and select a row to see the paths and reason. Use **Compare pictures…** to review a visual candidate.
4. Review the selected count and size. **Copy selected** opens a separate list of the proposed paths across all filters.
   Check the destination paths, then confirm **Copy files**. Originals remain in place.

| Result | Meaning |
| --- | --- |
| Exact copy | Two separate files had the same byte count, SHA-256 and contents when read back to back. Names may differ. |
| Hard link | Both paths refer to the same underlying file. This gives no extra copy. |
| Similar picture | A visual candidate with different contents. Resizing and editing can also defeat the comparison. |
| Possible edition | Related file names suggest an alternate version. Review the actual files. |
| Not found in checked files | The checked portion contained no match. Only these rows are selected by default. |
| Path conflict | Another object occupies or blocks the proposed path. Choose a different destination or resolve the conflict outside the app. |
| Not checked | A path was inaccessible, unsupported or changed during the check. Reconnect or correct the source and check again. |
| Copied and verified | The app published a new file without replacement and reread it against the original. |

Comparison results describe the files at the time of the check. If another app adds files to the second folder, check
again to catch new copies under other names. During copying, the app checks available space, writes to a new
temporary file next to the destination and checks the source and directory identities again.
Publication never replaces an existing path. On cancellation, low space or
disconnection, completed files remain. Reconnect the drive and run **Compare folders** again to continue. An interrupted
write may leave a hidden `.foradeck-part-…` file after a crash. It is skipped on future scans.

## Find duplicates

Select one folder in **Find duplicates**, allow reading and choose **Find duplicates** to start.
Review the two paths for each match. A hard link is another name for the same file.
This task leaves all files in place. To look for visually similar pictures across two folders,
use [Compare two folders](#compare-and-add-missing-files).

## Important folders and removable drives

After a successful comparison of a new pair, **Remember these folders…** opens **Folder protection** with
the two paths filled in. You can also open **Folder protection** from the task list.

- **Original folders** appear in the list of sources for future comparisons.
- **Folder with copies** is the shared destination for comparisons with your originals.
- **Skip during cleanup only** lets you protect other folders without adding them to the comparison list.

Choose **Save** to apply the settings. [Cleanup](storage-cleanup.md) skips all three groups. Removing a folder
from the list leaves its files in place. Saving settings does not start a scan or copy.

For each saved original folder compared with **Folder with copies**, the local profile keeps the last check time,
counts and up to 10,000 path and content fingerprints. Removing an original folder clears its record.
Changing or unlinking the folder with copies clears the comparison history for all originals.
These settings stay on this device.

Fora.Deck checks the volume and directory IDs of both folders and, when available, their creation times.
Some filesystems reuse directory IDs. Without a distinct creation time, a replacement at the same path can
be indistinguishable from the original. If an older profile lacks a creation time, the saved check must
postdate the folder's creation to confirm its identity. If the app cannot confirm the folder with copies,
verify the folder yourself and select it again in **Folder protection**.

**One known copy** means the two fully checked trees contained only one known independent instance of the source
contents. Other drives may contain additional copies. **Changed since copying** uses the last verified contents
of the same source path. A check date is historical. Recheck after changes or disconnection. The app never confirms
a current copy from the search index or a saved report.

Two files on one volume or on separate partitions of one physical drive can be lost together. The result states
whether the system can establish the physical relationship. A logical unit identifier alone cannot establish
independence. On Linux, direct ATA drives, local PCIe NVMe controllers and USB devices require hardware identifiers.
Unknown, virtual and multi-device arrangements can leave independence unconfirmed. Keep an additional copy
on another physical device.

**Remind me when the drive reconnects** is optional. While the app runs, it checks mounted volume and folder
identities. A stable filesystem UUID or volume GUID and the selected directory identity are required. A drive letter
alone cannot qualify. If the device is recognized at a different location, review and accept the path first.
With no stable identifier, choose the original drive manually. Confirm reading and run a fresh check to see new or
edited files since the previous observation. The reminder never reads file contents, copies or deletes files.
If a new reminder cannot be enabled, the previous protections and check history stay in effect.

## Existing photo albums

After comparing a folder containing photos or videos, open **Find albums and dates…**. The app proposes existing
folders using the destination layout, year and event words, matching names and confirmed file overlap. The **Date sources**
tab separates capture, digitization, metadata modification, dates in file and folder names, and filesystem timestamps.
File creation can mean that a copy arrived on this device. It cannot establish when a photograph was taken.

EXIF dates are read from bounded JPEG, TIFF, PNG and WebP headers when present. Some formats and late metadata
blocks have no accessible date. Scan names and visible stamps are clues. A date printed on a sign or calendar
may be unrelated to the event. **Check existing OCR for dates** uses only current text already recognized in
authorized search folders. It never starts OCR, downloads a model or grants access to other folders.

Review the suggested year, change it if necessary and choose an existing album. Check both proposed paths.
A source subfolder with the same year can be paired directly with the existing album to avoid a second nested year.
If a new year folder at any depth would duplicate an existing year elsewhere in the destination, the comparison
holds back its photos and videos until you select a more specific pair of folders.
Ambiguous folders are skipped. The review examines up to 2,000 source media files and 500 candidate folders.
**Confirm and use album** changes the paths for this comparison only. Recheck the folders before copying.
If the proposed paths would create separate folders for the same year, the app leaves those files unchecked.
Review the paths and select the files for the intended folder manually. Different events within one year folder
can still be selected together. Ordinary backups and transfers preserve the chosen directory layout.
Selecting an album leaves the files, folders and metadata unchanged.

## Make a portable backup or transfer

1. Choose **Create a backup**, a source and an empty destination. Add an optional description of up to 256 characters.
2. Allow reading and select **Review files**. Review any skipped paths, then select all or part of the checked files.
3. Choose **Copy selected**, confirm the paths and size, then choose **Copy files**.
   The app writes `Fora.Deck.json` before copying data. This description contains
   relative paths, directories, expected byte counts, SHA-256 digests and recovery instructions. A subset or
   incomplete source scan is identified in the description.
4. Keep `Fora.Deck.json` and the adjacent `Files` directory together. The files are ordinary, unencrypted files.
   Anyone with access can read both the files and the description.

A full transfer preserves the directory layout, including empty directories. For a tree of empty folders,
choose **Copy folder structure**. A selection includes the parent paths
of the selected files. The app copies file contents. Recreate required permissions in the destination environment.
Linux executable permissions, original timestamps, ownership, access control lists, extended attributes and link
relationships are outside this format. Case-insensitive path collisions and descriptions over 32 MiB are rejected.

## Resume an interrupted backup

Choose **Resume a backup** and select the original folder and the incomplete backup. You can also use
**Resume this backup** when a backup check finds missing files or when **Review files** detects
`Fora.Deck.json` in the destination. Check both paths, allow reading and choose **Check remaining files**.

Fora.Deck checks existing data and offers missing files only when the original bytes still match the description.
Review the selection and confirm the copy. Changed or unreadable destination files are left untouched.
The missing count includes files ready to resume. If you skip any, they remain listed as incomplete.
Resume again to finish the backup. If no valid description was written, start with an empty folder.

## Verify and restore without the original computer

- Choose **Check a backup**, select the backup folder, allow reading and select **Check backup**.
  Fora.Deck verifies every listed file's size and SHA-256. It distinguishes missing,
  changed and unreadable files. After the file checks it also checks the listed directories, including empty folders.
  Files outside the description are outside the check. The description itself is
  unsigned. Use a trusted source and retain an independent copy of the description to detect deliberate replacement.
- Choose **Restore files**, select the backup and a fresh empty folder, allow reading and choose **Check files to restore**.
  Select the files you want from the verified results, choose **Restore selected** and confirm the paths.
  The app rereads each restored file. Try this in a separate folder before relying on a backup.
- **Without Fora.Deck**, open `Files` in the file manager, verify the expected sizes and SHA-256 values against
  `Fora.Deck.json` using a local checksum tool, then copy the contents of `Files` into an empty folder. Missing files
  require another copy of the original.

## Reconnect links after a transfer

After a transfer, verification or restore, review the checked copies. On a new computer load the appropriate
profile first. If prompted, enter the previous absolute folder path, even if the old drive is disconnected.

- **Review My files links…** appears when the profile has saved files. It matches paths relative to the old folder
  and skips destinations already in **My files**. Tick the links to update. The copies inherit tags and favorite
  status unless they already have their own. Search folders, indexing permissions and history stay unchanged.
- **Review application paths…** matches checked application files to known catalog paths. Select only trusted
  replacements. The app preserves launch configurations and runs no programs during recovery.

Choose **Apply selected**. Fora.Deck rechecks the files and volume before saving. If a selected link or copy
changed, check the transfer again. The originals stay in place. Use the normal profile recovery tools for
application paths outside the transfer.
