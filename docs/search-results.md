# Finding and sharing local files

[Documentation index](README.md) · [User guide](usage.md) · [Search scope and recent files](file-search.md)

## Choose what to search

Use **Connect a folder** to choose a folder and decide whether Fora.Deck may recognize text in its
images. The query stays in the field while you configure the folder. The **Files** source selector
lets you narrow a search to filenames, document text, text in images, scenes or speech. If a source
is unavailable, its empty result explains what needs attention. Check the selected folders and the
status of the relevant recognizer before assuming a missing result means a file is absent.

If you connected a single folder by name and a local OCR engine is ready, an empty result offers
**Enable OCR for this folder…**. Review the folder and selected sources, then choose **Save**.
Changing the folder clears the OCR request. Until you save, the search still uses the original
permissions. Words used as date filters, tags and filename extensions do not require OCR language packs.

Source filters also apply to tags, dates and masks. For example, choose **Text in images** and
enter `*.png today` to see today's PNGs with indexed text. Use **By name** or **Everywhere** to
find a new file before recognition finishes. A source-only filter uses the existing index and
does not start a model.

In quick search, **All** shows up to two matching applications above the file results. You can launch
an application immediately, while filenames and content matches are still arriving. Use
**Applications** for the full application ranking or **Files** for an explicit source. A calculation,
a directory path and an `@` workspace query still use their own result lists.

With a [smart folder](organizer.md) open, quick search can look across connected locations.
Changing its source or switching to **Applications** leaves the smart folder in place.
Press **Esc** to return to the same selection and filters. The next quick search starts with
the previous library settings. Choose **Open Fora.Deck** to leave the smart folder and run
the quick query in the library. Changes you confirm in **Connect a folder** apply to both windows,
so disconnecting a location removes its matches from the open folder as well.

With an empty quick search, **All** includes the most recently used available application and recent
files. **Files** shows just the files. Hidden recent folders stay searchable when you type a query.
**Clear recent** clears the list in this profile. It leaves files, the index and launch counts intact.

## Check the result

The first line of a text match highlights the words in context and shows the line, paragraph, PDF
page or speech time. The second line identifies the file and folder. Select a row to inspect the image
or a longer, selectable quote in the library. Press **F3** to open a larger preview from either search
field. The full path stays selectable even if the filename is shortened to fit. The transfer controls
stay below the preview as you scroll through the file. If the controls need more room, scroll within
their panel or use **Tab** and **Shift+Tab** to move between actions. Press **Space** to use the
focused button. **Esc** or **F3** returns to the query and selected row.

When you search for several words, the preview prefers the full phrase if it appears together.
If the words occur separately, the preview highlights individual matches. Put the phrase in
quotation marks to require it.

On small screens at large text sizes, quick search shortens **Preview**, **Copy excerpt** and
**Add to attachments** to **F3**, **Text** and **Attach** or shows their icons. Hover for the full
action name. If a notification replaces the source controls, dismiss it to bring them back.

* For a screenshot, **Copy excerpt** in the list copies the matching lines when they fit in the
  short excerpt. Open the preview to select nearby text as well.
* For a PDF with indexed text, use the arrows or **Ctrl+Page Up** and **Ctrl+Page Down** to step through
  occurrences. **Zoom to match** centers the selected passage. **Fit page** shows the full page.
  When an exact phrase continues onto the next page, both parts are highlighted on their respective
  pages. The counter shows a plus sign if navigation stops at the first 1,000 matches. Scanned pages need a
  searchable text layer. PDF preview uses the same local PDFium runtime as document indexing.
* For a video match, the preview starts at the matching speech time or strongest matching scene.
  Choose another timestamp to inspect that frame with local FFmpeg. **Copy time** copies the
  timestamp. **Play from** appears when ffplay is available. Speech playback starts up to a second
  early for context. Speech search requires a configured local speech recognizer.

## Copy or drag

| Action | What the receiving application gets |
| --- | --- |
| **Copy file** or **Ctrl+C** on a file result | A reference to the original local file |
| **Copy image** | Decoded image pixels |
| **Copy path** | The path as plain text |
| **Copy excerpt** | The short result excerpt, or the selected text or longer quote when used inside the preview |
| **Copy with source** | The quote, native path and location in the source |

When part of the search query is selected, **Ctrl+C** copies the selected query text. Use **Tab**
in the search field or right-click a result for more actions. Drag a result, card or preview into a
compatible chat or editor to offer a copy. Fora.Deck never requests a move. If the recipient cannot
accept the file, use **Show in folder**. On systems without item selection support the folder opens
instead. Use **Add to attachments** to collect several files across searches and inspect the set
before transferring it. See [Prepare attachments](attachments.md) for clipboard PNGs and ZIP copies.

**Copy image** decodes the picture in the background. Wait for **Image copied** before pasting.
If you copy another result first, the newer request takes priority. Disconnecting the folder cancels
the pending copy. On Wayland, keep Fora.Deck active until the confirmation appears.

File actions check that the source is still available and matches the result. After you change the
folders or exclusions used for file search, copy an indexed result again. This also applies if you
reconnect a folder. Individually saved files and explicit attachment sets have their own checks.
An application that already received a path can keep it. Keep the original unchanged until the
receiving application finishes reading it.
