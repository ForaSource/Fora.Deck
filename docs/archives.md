# Folder comparisons, albums and backups

[Documentation](README.md) · [File search](file-search.md) · [Profile recovery](profile.md)

Open **My files → Archives** to compare ordinary folders on connected local drives or make a readable backup of selected files.
Use **Settings → Profile** separately to back up the application catalog and settings.

## Choose a scope

In **Protected folders…**, add important folders, choose a reference archive and specify any other cleanup exclusions.
Cleanup reviews skip those locations. Removing a location from the list leaves the files in place. If a new
reconnection reminder cannot be enabled, the previous protections and check history stay in effect.

Selecting a source for comparison does not enable file search, content indexing or activity history. Choose
**Read files for this check** to allow access to the selected folders, including hidden files. Changing the paths or
operation clears this choice. You can compare two folders without saving either one in the profile.

Choose separate source and destination trees. Avoid roots containing archives of themselves. The scanner skips
symbolic links, junctions, special files, inaccessible entries, nested volumes, interrupted staging files and paths
that cannot be copied safely between Windows and Linux. A scan stops after 250,000 entries or 128 MiB of path
data per tree. A partial result covers only the checked part. **Skipped paths…** shows examples.
ZIP, RAR, 7z and similar containers are compared as ordinary files. Their individual members remain unchecked.

## Compare and add missing files

1. Select **Compare folders** and choose the source and archive. Enable **Compare pictures visually** to look for
   possible resized or recompressed images. This step uses small local color grids and requires no model.
2. Allow reading, then select **Check**. The app scans both folders on a worker thread. **Stop** interrupts the work.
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

**Find duplicates** applies the same checks within one folder. It only reports candidates and links.

Comparison results describe the files at the time of the check. If another app adds files to the archive, check
again to catch new copies under other names. During copying, the app checks available space, writes to a new
temporary file next to the destination and checks the source and directory identities again.
Publication never replaces an existing path. On cancellation, low space or
disconnection, completed files remain. Reconnect the drive and run **Compare folders** again to continue. An interrupted
write may leave a hidden `.foradeck-part-…` file after a crash. It is skipped on future scans.

## Important folders and removable drives

When you compare an important folder with the reference archive, the local profile retains the last check time,
counts and up to 10,000 path and content fingerprints for that folder. Removing the important folder clears its
record. Selecting a different reference archive clears the comparison history. These settings are local to the device.

Fora.Deck checks the volume and directory IDs of both folders and, when available, their creation times.
Some filesystems reuse directory IDs. Without a distinct creation time, a replacement at the same path can
be indistinguishable from the original. If an older profile lacks a creation time, the saved check must
postdate the folder's creation to confirm its identity. If the app cannot confirm the archive, verify the
folder yourself and select it again in **Protected folders…**.

**One known copy** means the two fully checked trees contained only one known independent instance of the source
contents. Other drives may contain additional copies. **Changed since copying** uses the last verified contents
of the same source path. A check date is historical. Recheck after changes or disconnection. The app never confirms
a current copy from the search index or a saved report.

Two files on one volume or on separate partitions of one physical drive can be lost together. The result states
whether the system can establish the physical relationship. A logical unit identifier alone cannot establish
independence. On Linux, direct ATA drives, local PCIe NVMe controllers and USB devices require hardware identifiers.
Unknown, virtual and multi-device arrangements can leave independence unconfirmed. Keep an additional copy
on another physical device.

**Offer a check when the archive reconnects** is optional. While the app runs, it checks mounted volume and folder
identities. A stable filesystem UUID or volume GUID and the selected directory identity are required. A drive letter
alone cannot qualify. If the device is recognized at a different location, review and accept the path first.
With no stable identifier, choose the original drive manually. Confirm reading and run a fresh check to see new or
edited files since the previous observation. No background copying or deletion takes place.

## Existing photo albums

After comparing a folder containing photos or videos, open **Find albums and dates…**. The app proposes existing
folders using the archive layout, year and event words, matching names and confirmed file overlap. The **Date sources**
tab separates capture, digitization, metadata modification, dates in file and folder names, and filesystem timestamps.
File creation can mean that a copy arrived on this device. It cannot establish when a photograph was taken.

EXIF dates are read from bounded JPEG, TIFF, PNG and WebP headers when present. Some formats and late metadata
blocks have no accessible date. Scan names and visible stamps are clues. A date printed on a sign or calendar
may be unrelated to the event. **Check existing OCR for dates** uses only current text already recognized in
authorized search folders. It never starts OCR, downloads a model or grants access to other folders.

Review the suggested year, change it if necessary and choose an existing album. Check both proposed paths.
A source subfolder with the same year can be paired directly with the existing album to avoid a second nested year.
If a new year folder at any depth would duplicate an existing year elsewhere in the archive, the comparison
holds back its photos and videos until you select a more specific pair of folders.
Ambiguous folders are skipped. The review examines up to 2,000 source media files and 500 candidate folders.
**Confirm and use album** changes the paths for this comparison only. Recheck the folders before copying.
If the proposed paths would create separate folders for the same year, the app leaves those files unchecked.
Review the paths and select the files for the intended folder manually. Different events within one year folder
can still be selected together. Ordinary backups and transfers preserve the chosen directory layout.
Selecting an album leaves the files, folders and metadata unchanged.

## Make a portable backup or transfer

1. Choose **Back up or transfer**, a source and an empty destination. Add an optional description of up to 256 characters.
2. Read and check the source. Review any skipped paths, then select all or part of the checked files.
3. Confirm the paths and size. The app writes `Fora.Deck.json` before copying data. This description contains
   relative paths, directories, expected byte counts, SHA-256 digests and recovery instructions. A subset or
   incomplete source scan is identified in the description.
4. Keep `Fora.Deck.json` and the adjacent `Files` directory together. The files are ordinary, unencrypted files.
   Anyone with access can read both the files and the description.

A full transfer preserves the directory layout, including empty directories. A selection includes the parent paths
of the selected files. The app copies file contents. Recreate required permissions in the destination environment.
Linux executable permissions, original timestamps, ownership, access control lists, extended attributes and link
relationships are outside this format. Case-insensitive path collisions and descriptions over 32 MiB are rejected.

If interrupted, select **Resume a backup** with the original source and the incomplete backup. The app checks
existing data and offers missing files only when their original bytes still match the description. Changed or
unreadable destination files are left untouched. The missing count includes files ready to resume. If you skip
any of them, they remain listed as incomplete. Resume again to finish the backup. If no valid description was
written, start with an empty folder.

## Verify and restore without the original computer

- **Check a backup** reads the description and verifies every listed file's size and SHA-256. It distinguishes missing,
  changed and unreadable files. After the file checks it also checks the listed directories, including empty folders.
  Files outside the description are outside the check. The description itself is
  unsigned. Use a trusted source and retain an independent copy of the description to detect deliberate replacement.
- **Restore to an empty folder** checks the backup before offering eligible files. Select a fresh empty folder, confirm
  the paths and restore. The app rereads each restored file. Try this in a separate folder before relying on a backup.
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
