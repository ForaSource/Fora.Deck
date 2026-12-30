# Prepare attachments

[Documentation index](README.md) · [Search results](search-results.md) · [Check a document list](organizer.md#check-a-document-list)

## Find and attach a screenshot

1. Choose **Find a file** in the tour or the empty library. Choose the folder where you save screenshots.
   Turn on **Recognize text in images** and choose **Connect**. The language list shows what the local
   recognizer can read. No photo model is required.
2. Enter a distinctive error code such as `LNK2019`. The [folder watcher](file-search.md#how-updates-work)
   can find a new file by name before recognition finishes. Keep the query open while processing completes.
3. Read the text around the code. Press **F3** to check the screenshot, then **Esc** to return to the same
   result. Check the image for private information before sharing it.
4. Drag the result into a draft or choose **Copy file** and paste it into an application that accepts local
   files. For an editor that accepts pixels, use **Copy image** in the preview. If neither works, choose
   **Show in folder** and select the file in the receiving application.

The receiving application decides what it can accept. Fora.Deck offers a copy and leaves sending the draft to you.
If the file changes before the application requests its path, repeat the search and check the new version.
See [Copy or drag](search-results.md#copy-or-drag) for paths, quotes, timestamps and keyboard shortcuts.

## Collect several files

Choose **Add to attachments** on each result. The set stays available as you change queries.
In quick search, press **Tab** for the selected file's actions. To review names, sizes and paths,
open **Search options → Attachments** in quick search or **Attachments** in the Files workspace
or **My files → Smart folders**.
You can also start from **Add → Prepare attachments…** and choose files directly with **Add files…**.
This does not add their parent folders to search. A set holds up to 256 files during the current session.

- Choose **Paste image as PNG** or press **Ctrl+V** in the set to save an image from the clipboard.
  Clipboard access happens on request. The image limit is 40 megapixels and 160 MiB of decoded data.
  Temporary PNGs remain readable until Fora.Deck exits, even after you clear the list.
  On normal exit, Fora.Deck removes its unchanged PNGs and the empty temporary folder.
  Edited or replaced files, separate copies and other items in that folder stay in place.
  If a temporary folder is moved or replaced, the next paste uses a fresh folder.
- **Remove selected** and **Clear set** change only the list. Review the remaining files, then drag
  **any row** to transfer the whole set or use **Copy files** (**Ctrl+C**).
- If a file changed or its drive became unavailable, remove the entry and check it again before adding it.
  Fora.Deck rechecks the set when a recipient asks for the file references. If any entry has
  changed, review the whole set and copy it again. A recipient can save a path immediately and
  open it later. Keep the files unchanged and Fora.Deck running until it finishes. If you plan
  to edit the originals, [create a separate copy](#create-a-separate-copy) before sharing.

## Create a separate copy

Choose **Create a copy…**, select a destination folder and enter a new name. Builds with ZIP support also
offer **Create a ZIP instead of a folder** for sets up to 64 MiB in total before compression.
The result is unencrypted. Both options place all files at one level.

Choose **Review copies**. Check the full destination, total size and proposed names. Two files named
`invoice.pdf` become `invoice.pdf` and `invoice (2).pdf`. Confirm with **Create folder** or **Create ZIP**.
An existing destination will block the operation, including one created after the preview.

Cancellation or a disconnected drive can leave verified files in a partially filled new folder.
Check the destination before retrying with a new name. The originals stay in place.
To preserve directory structure and recover files on another computer, use [Backup and restore](archives.md#make-a-portable-backup-or-transfer).
