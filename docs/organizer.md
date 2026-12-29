# Organize files and check documents

[Documentation index](README.md) · [File search](file-search.md) · [Attachments](attachments.md)

## Save a smart folder

In **Files**, try `452`, select a source and choose **Save search**. Name the folder **Order 452**.
The editor keeps the source, sidebar tags and **Favorites only** selection. You can also start
with **My files → Smart folders → New smart folder**.

1. Combine words, [dates](file-search.md#combine-a-date-and-a-file-type), tags and
   [file filters](file-search.md#combine-file-filters). New rules preserve grouped expressions
   and evaluate relative dates when opened. Older rules retain their original syntax until
   you edit the query.
   Enter extensions such as `pdf, docx` in the formats field. Choose a search location or a subfolder
   inside it. A rule can narrow an existing search, but cannot grant access to a folder.
   Use the location selector for paths. Filename patterns such as `2026*` work in the query field.
2. Check the preview of up to 30 matches. Uncheck an unwanted file to exclude its path from this rule.
   To undo an exclusion, select the path under **Excluded files** and choose **Include again**.
3. Save the rule. **Open** runs it against the current index. The same original can appear in several
   smart folders. Newly indexed matches appear automatically in an open folder.
4. **Edit**, **Pause** or **Resume** the rule in **My files → Smart folders**. Pausing keeps the exclusions and leaves
   [folder indexing](usage.md#smart-search) running. **Remove** forgets the rule and its exclusions.
   The original files stay in place.

An open folder follows changes to its saved filter. Pausing or removing it returns you to **My files → Smart folders**.
If the rule changes while you edit it, reopen it to review the latest conditions before saving.
Disconnecting a search location hides its matches. Reconnecting it keeps the rule's exclusions.

When Downloads is connected, **Sort downloads** suggests a folder for PDF, DOCX and ODT documents.
Review and edit the conditions before saving. For **Photo album**, try a subject such as `airplane`.
The default **Everywhere** source can use names, tags and available recognized text without a visual model.
Choose **Photos** to search only by visual similarity to your description. This needs the optional model.
Searching by sample image closes the current smart folder. Remove the sample or type a description to
enable **Save search** again. Opening a smart folder clears the sample and runs its saved conditions.
Opening the library from quick search carries the sample over without connecting its folder.
If the file disappeared or its size or modification time changed, the library restores your text query.
Check each suggested picture. To compare photographs with existing albums on disk, see
[Existing photo albums](archives.md#existing-photo-albums).

## Check a document list

Open **My files → Smart folders → Check a list**. Paste up to 40 short requests, one per line, and choose **Check list**.

```text
Invoice 452
Договор №9134
Договор ООО «Восток»
Certificate
approved terms.pdf
Order 452: contract, invoice and certificate
```

When a number is unavailable, enter the document type and optionally the counterparty.
Even a single match needs review. Expand the row and select a file to see its evidence.
An invoice marked as issued in error or carrying a payment warning also needs a manual check.

For an order with several document types, use the short form in the last example or
`по заказу 452 нужны договор, счёт и акт`. Each type gets its own row. Look for an explicit link
to the order because the contract and invoice can have different numbers.

Search uses connected locations and enabled sources. To find a reference inside a file with an unrelated
name, allow document text under **Smart search** and wait for indexing. An exact filename request checks
names. Hover over the checked sources to see which folders allow text search. In document references,
`501 / 26` and `501/26` match the same number. Typographic hyphens also match ordinary hyphens.
The quote keeps the punctuation printed in the file. Use the displayed location, quote and preview
to confirm the right party and edition.

| Status | What to check |
| --- | --- |
| **Found** | A single strong match was identified. Check the original before sending it. |
| **Options available** | The evidence is incomplete or there are alternatives. Expand the row and compare the candidates. |
| **Not found in the checked locations** | Check search scope, exclusions, drive availability, recognition and indexing progress. |

A check examines up to 100 matches per lookup. The checklist checks the beginning of each indexed text
for conflicting parties, tentative versions and cancellation notices. A partial-results warning can mean
that indexing paused, a location was unavailable or a lookup reached its limit. Check again after indexing
finishes. Editing the request or changing the index can invalidate the answers. Select a file under its
request and choose **Add selected file** to collect it in [Attachments](attachments.md).
Fora.Deck does not access a mailbox or send the files.

## Review relationships and reporting periods

Select a candidate and choose **Related documents**. References in the file name or heading can connect
a contract, an invoice and a certificate. A date alone is insufficient. When an invoice number repeats,
different issue dates or contract references can indicate separate transactions. Compare the originals
if the details differ or a counterparty is missing.

**My files → Smart folders → Review reports** groups candidates by year. The local rules look for report titles and explicit
periods in file names and indexed text. A modification date or a comparison with another year is insufficient.
Conflicting years and ranges such as `2022–23` need a manual check.
Read the evidence, then choose **Set year** to correct it or **Use detected year** to discard your correction.
After a reset, the same document stays selected if its revision is still available.
Corrections are local to the current file revision and leave document contents and metadata untouched.

The review checks a selection of up to 300 documents. The **Related documents** view uses up to ten
references from the selected file. The checklist and review assess the first 12,000 characters of available text.
References, qualifications and corrections deeper in a long document can be missed. The edition and
signature labels are clues. Inspect the original to confirm a signature, approval or retention requirement.

Set **Folder with copies** in [Backup and restore → Folder protection](archives.md#important-folders-and-removable-drives)
and save it. Return to the report review, choose **Check archive copies…** and confirm reading the folders.
The review distinguishes a matching copy on the same drive from one on a separate physical device.
Keep the original if protection is uncertain. A project name alone does not mark a report as a draft.
Only a past-period draft in Downloads with a verified separate
copy can prompt a cleanup review. Partial results, favorites, workspace references, protected paths
and detected sensitive content suppress that suggestion. No files are removed from the review. [Drives](storage-cleanup.md)
requires a separate check and confirmation before using the system trash.
