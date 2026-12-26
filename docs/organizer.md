# Organize files and check documents

[Documentation index](README.md) · [File search](file-search.md) · [Attachments](attachments.md)

## Save a smart folder

In **Files**, try `452`, select a source and choose **Save search**. Name the folder **Order 452**.
The editor keeps the source, sidebar tags and **Favorites only** selection. You can also start
with **Organizer → New smart folder**.

1. Combine words, [dates](file-search.md#combine-a-date-and-a-file-type), tags and file extensions.
   Enter extensions such as `pdf, docx` in the formats field. Choose a search location or a subfolder
   inside it. A rule can narrow an existing search, but cannot grant access to a folder.
   Use the location selector for paths. Filename patterns such as `2026*` work in the query field.
2. Check the preview of up to 30 matches. Uncheck an unwanted file to exclude its path from this rule.
   To undo an exclusion, select the path under **Excluded files** and choose **Include again**.
3. Save the rule. **Open** runs it against the current index. The same original can appear in several
   smart folders. Newly indexed matches appear automatically in an open folder.
4. **Edit**, **Pause** or **Resume** the rule in **Organizer**. Pausing keeps the exclusions and leaves
   [folder indexing](usage.md#smart-search) running. **Remove** forgets the rule and its exclusions.
   The original files stay in place.

An open folder follows changes to its saved filter. Pausing or removing it returns you to **Organizer**.
If the rule changes while you edit it, reopen it to review the latest conditions before saving.
Disconnecting a search location hides its matches. Reconnecting it keeps the rule's exclusions.

When Downloads is connected, **Sort downloads** suggests a folder for PDF, DOCX and ODT documents.
Review and edit the conditions before saving. For **Photo album**, try a subject such as `airplane`.
The default **Everywhere** source can use names, tags and available recognized text without a visual model.
Choose **Photos** to search only by visual similarity to your description. This needs the optional model.
Check each suggested picture. To compare photographs with existing albums on disk, see
[Existing photo albums](archives.md#existing-photo-albums).

## Check a document list

Open **Organizer → Check a list**. Paste up to 40 short requests, one per line, and choose **Check list**.

```text
Invoice 452
Договор №9134
approved terms.pdf
Order 452: contract, invoice and certificate
```

For an order with several document types, use the short form in the last example or
`по заказу 452 нужны договор, счёт и акт`. Each type gets its own row. Look for an explicit link
to the order because the contract and invoice can have different numbers.

Search uses connected locations and enabled sources. To find a reference inside a file with an unrelated
name, allow document text under **Smart search** and wait for indexing. An exact filename request checks
names. Use the displayed location, quote and preview to confirm the right party and edition.

| Status | What to check |
| --- | --- |
| **Found** | A single strong match was identified. Check the original before sending it. |
| **Options available** | The evidence is incomplete or there are alternatives. Expand the row and compare the candidates. |
| **Not found in the checked locations** | Check search scope, exclusions, drive availability, recognition and indexing progress. |

A check examines up to 100 matches per lookup. A partial-results warning means some sources or candidates
could not be checked. Editing the request or changing the index can invalidate the answers. Select a file
under its request and choose **Add selected file** to collect it in [Attachments](attachments.md).
Fora.Deck does not access a mailbox or send the files.

## Review relationships and reporting periods

Select a candidate and choose **Related documents**. References in the file name or heading can connect
a contract, an invoice and a certificate. A date alone is insufficient. Check the counterparty if it is
missing, and compare the original files when another edition is suggested.

**Organizer → Review reports** groups candidates by year. The local rules look for report titles and explicit
periods in file names and indexed text. A modification date or a comparison with another year is insufficient.
Read the evidence, then choose **Set year** to correct it or **Use detected year** to discard your correction.
Corrections are local to the current file revision and leave document contents and metadata untouched.

The review checks a bounded selection of up to 300 documents and the first 12,000 characters of available
document text. References deeper in a long document can be missed. The edition and signature labels are clues.
Inspect the original to confirm a signature, approval or retention requirement.

Choose a reference folder in [Archives](archives.md), then use **Check archive copies…** and confirm reading
the folders. The review distinguishes a matching copy on the same drive from one on a separate physical device.
Keep the original if protection is uncertain. Only a past-period draft in Downloads with a verified separate
copy can prompt a cleanup review. Favorites, workspace references, protected paths and detected sensitive
content suppress that suggestion. No files are removed from the review. [Storage](storage-cleanup.md)
requires a separate check and confirmation before using the system trash.
