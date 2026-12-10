# AudioLibraryToolkit desktop client

This is a separate Electron project. It communicates with the C++ executable through
the toolkit's [public worker protocol v1](https://github.com/guyker/AudioLibraryToolkit/blob/main/docs/api/worker-protocol-v1.md); it does not link to backend code or share a
C++ ABI. Its build requires no backend checkout or C++ compiler.

Read the [design](DESIGN.md), [features](docs/features/index.md), [setup guide](docs/guides/setup.md),
[development/packaging guide](docs/guides/development.md) and [knowledge](docs/knowledge/index.md).

## Development

From this directory:

```text
npm ci
npm test
npm run build
npm run dev
```

`npm run package:win` creates a Windows NSIS installer; `npm run package:linux` creates a Linux AppImage. These package
the UI and TypeScript worker client, not the C++ backend or FFmpeg.

In the app's Settings, choose or discover a separately built `AudioLibraryToolkit` executable. Optionally select its
config file. Settings can load and edit an existing backend configuration or explicitly create an editable default
from the backend's shipped template, without overwriting an existing file. After a toolkit upgrade, open
**Settings > Backend connection**, load the existing configuration, and choose **Check for configuration update**.
The check shows whether an update is needed; confirm to migrate or cancel to leave the file alone. Every backend
setting is listed on a Settings tab; select or point at the "?" beside it for what it does and what changes when you
edit it. **Restore defaults** resets only the selected page after confirmation; review and Save to apply.
On Library & paths this clears the output root/source list, never the folders themselves.
Add and name source folders in **Settings > Library & paths**. Convert audio, Build a catalog and Repair metadata use that configured
list rather than a second manual source field. Check one or more **Libraries to process**; initial checks follow
Settings, but changes (including temporarily checking a disabled source) stay private to this session.
Folder exclusions selected from the inline **All folders** picker persist separately in Desktop user data, not in the
backend configuration. They are remembered per operation and library and are not carried over when a library's root changes.
Notifications are also saved in Desktop user data, separately from folder exclusions and backend settings. After restart,
the app restores up to 50 notices with their details and the backend/configuration connection they came from; the drawer
stays closed, while important restored notices remain in the shared **Needs attention** alert. If the app closed during
an operation, a recovery notice points to **Unfinished work**. The page and other temporary selections return to their
defaults; saved preferences and folder exclusions remain governed by their existing stores.
Selected sources run sequentially, stopping on failure or cancellation. Conversion previews them all before confirmation.
Convert, repair and scan offer one **Pause** button. Choose **After the current album** (default) or
**After the current track** in **Settings > Library work > Pause policy**, then **Save library work settings**.
The saved policy also applies when resuming. Paused or interrupted (crashed or killed) runs
are listed under **Unfinished work**, where you can resume, retry failed items or dismiss them; the desktop and
toolkit must be updated together for this feature.
At startup, the status line **Checking for saved jobs before starting new work…** is shown before new runs are
allowed. Open **Notifications** beside operation status to review app notices and **Unfinished work**.
Job cards and detailed failures appear there when their owning task is selected; other pages show a compact
notice with **View**. New errors open the drawer automatically; Close or Escape hides it without moving the form.
A compact **Needs attention** alert also appears in the shared top panel for errors and important recovery issues,
with a context icon and task summary. It remains visible across pages even after the drawer is closed; click it to
open Notifications. Routine activity and jobs paused by you do not show this alert, and resolving the last important
issue removes it.
**Refresh unfinished work**
only reloads saved job status; **Resume** actually continues the selected job and may need time to restore
saved results before processing continues.
If a job's output drive is unavailable, reconnect it and select **Refresh unfinished work**. Dismissing a
conversion or repair does not remove its in-progress marker; if it remains, use a different output folder
or resolve the marker before reusing that folder.
Same-root and parent/child collections cannot be selected together, even with folder exclusions.
Only overlapping collections enabled in Settings start unchecked, with an explanation; unrelated enabled collections
stay selected. Disabled overlapping entries do not deselect them. Settings is never changed automatically. Deselect one
collection before selecting another overlapping one. Source checks resolve directory aliases and equivalent Windows spellings
such as `R:\music` and `\\?\R:\music`; unavailable folders cannot be selected.
Settings > Library & paths shows overlap and unavailable-folder notices beside each entry. These configuration notices
are separate from current-run selection warnings, saved-database replacement notices and operation failures.
Missing disabled entries do not block other collections.
If **Build catalog** overlaps already saved catalogs, it offers **Replace saved collections** after listing their
names and counts. Replacement requires confirmation and a verified database backup. Included folders and files directly
in the collection root are scanned;
scoped replacement requires an updated backend. Cancel to keep the current catalog.
It removes the affected collections' entire saved data/history, even data outside the new root, and rereads files
into the selected collection; excluded data from replaced collections is removed. Failure before database commit leaves old catalogs intact. Deselecting a collection
alone never changes saved data; normal Quick/Deep rescans are unchanged.
Each selected source shows an approximate album-folder count, calculated in the background without reading audio.
Use **All folders** beside a selected source to choose included subfolders; long names can be scrolled horizontally.
Conversion and repair show non-mutating
previews before execution; MP3 conversion has per-issue tag choices. Duplicate detection only writes a report; the report
lets you open each matching album's folder, select duplicate albums and explicitly confirm copying them for review to
`<output root>/quarantine`. Duplicate review never moves or deletes source albums, and every album in a group can be
selected because the originals stay in the library.
**Catalog library** publishes directly to shared SQLite through the worker. Optional extraction groups under **Choose what to extract** can disable
raw tags, findings, integrity decoding or signal measurements per run; identity, technical properties, normalized
tags and structure remain required. These records are saved to the catalog database; **Catalog JSON files** are an
optional additional export. Original FLAC metadata archives are separate. JSON and byte-exact native FLAC metadata
are optional exports, not prerequisites.
Open **Scan guide** beside Scan depth to see what each depth does and a timing reference after a successful matching run in the current
session. It is unavailable on the first matching run and can vary with file changes, reuse and system load.
Open the **Database** panel (Data › Database, or the "Database" button on Catalog library) for every database action.
**Overview** shows database facts, statistics and items needing attention, and can check integrity or create a
backup. **Collections** finds database entries that are no longer in Settings, including forgotten entries and
saved-root overlaps, and per collection can list missing files, change the source folder after a move, prune removed
history (preview first, backup required) or start a rescan. **Maintenance** optimizes the database or restores a
backup (the current database is backed up first). Removing a source in Settings only removes its default selection;
it does not delete catalog records. **Forget** excludes saved records from duplicate matching but keeps the root
reserved. **Delete saved data** requires a SQLite backup and permanently removes only database rows after the backend
validates the backup. Source files and external exports are never changed by these actions.
**Find duplicates** lists committed libraries and sends their
stable IDs to the worker; it does not open SQLite or read catalog exports directly. The duplicate, track-duplicate
and export collection pickers refuse selecting identical or nested source roots together, without starting work.
On first opening the page, **Ready only** is selected and every collection is unchecked. The **Ready only**,
**Not ready** and **All collections** buttons show counts and filter immediately without clearing selections.
Choose the collections to compare, then click
**Find duplicates (N collections)** in the **Not searched yet** status panel; afterwards the same panel offers
**Search again** or **Update results**. Checkbox changes do not start or cancel searches, even while a search is running.
Choices are retained when navigating away and back. Removing the last choice keeps the prior results visible
and disables Find until a collection is selected.
It immediately shows catalog-readiness checking, including current-stage counts when the backend provides them,
and shows report-loading feedback after an explicit search. **Stop loading** cancels report
preparation without retrying automatically.
Catalog inputs and Find wait for those checks; inventory errors stay visible with a **Refresh collections** action
(it only re-reads the catalog folders; it does not rescan music or touch displayed results).
The single-catalog form appears only after the backend reports that inventory is unsupported.
The search uses the selected catalog data without rescanning audio. Desktop keeps the previous
report visible during replacement and marks whether search results still match the selected collections, catalog
contents and settings. Out-of-date results explain why, appear dimmed with their groups collapsed, and disable copy actions;
the **Update results** action reruns matching for the current selection. Each collection row identifies whether it
appears in the displayed results. Results are loaded only from a search performed in this Desktop session;
existing duplicate-results JSON files cannot be opened in the Find duplicates panel. Only one report is displayed at
a time, with its filename, creation time and the compared collections, source folders and album counts when recorded.
**Close results** unloads the displayed results without deleting the file. Previous searches are not automatically
reopened or tracked; after restarting, select collections and run Find again. Results remain available when navigating
between Library work pages. Review changed albums before confirming a copy.
When results are ready, the page stays at your current scroll position. A notice beside the search action shows
how many duplicate groups are available below; click **View results** or scroll manually to inspect them.
After loading the report, Desktop can pre-check candidates using a configurable profile; each suggestion explains its
evidence, and you can change selections before separately confirming a copy for review. Weak matches, edition differences,
incomplete evidence and unique companion files stay for review. The toolkit CLI/menu do not perform this automatic
selection.
The group list and individual groups collapse. **Match evidence & differences** separates matcher signals from
report-snapshot tag/audio differences, unpaired tracks, and differing or album-only companion files. Expand a group's
comparison to inspect aligned files, full tag differences, audio properties and scan-time artwork/integrity details
side by side before selecting an edition.
Recursive reports include nested CD/bonus tracks and SHA-256 differences for external artwork and companions.
**Find track duplicates** compares stored whole-file and verified decoded-audio hashes across selected ready catalogs.
It does not reopen or decode source audio and writes a separate JSON report; the report path is editable and existing
files are never overwritten. In the **Database** panel, use the **Export** tab to preview committed records
and their available extraction groups, then export selected data as CSV tables or JSON. Optional audio-format and
finding-code filters use saved catalog values only; source audio is not reopened. Existing export files are never
overwritten.
Repair keeps its own session-only library choices; **Use another folder** also allows an ad-hoc repair.
Conversion/catalog errors and Catalog's **Tracks that could not be read** offer **Quick repair** for failed tracks or
their albums. Repair opens with those targets and suggested checks; review and adjust them, preview, then confirm
**Start repair**. Nothing runs automatically. Suggestions may not resolve missing files or access errors.
Only selected audio is inspected; unchanged companions in repaired folders may be copied. Original libraries stay
read-only. Targeted repairs require an updated worker advertising `repair.paths.v1`.
**Repair metadata** can optionally limit its fresh inspection to files with exact finding codes from a ready catalog
for the same source folder. Catalog findings narrow candidates only; they do not prove a defect or authorize a repair.

The UI owns interaction, not media-processing policy. It uses only a compatible installed executable at runtime;
backend configuration, protocol validation, source protection and verified output installation remain authoritative.
The workspace's Node client is frontend-framework-independent and is not part of the toolkit installation.
