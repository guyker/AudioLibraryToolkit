# UI-F-001: Independent desktop workflows

Status: experimental

## Behaviour
Contextual "?" help across Convert audio, Catalog library, Find duplicates, Repair metadata and Settings
explains when to use non-obvious options, their cost and whether they affect outputs or saved preferences.
Help opens on hover, keyboard focus or click; Escape dismisses it without changing focus or field values.
An optional **Scan guide** beside Scan depth describes the default work and purpose of Standard, Verify and Analyze, displays the effective
optional groups, and explains Quick, Deep and replacement rereads. A pre-run timing reference is available only
after a successful matching non-replacement batch in the current session; it is not a guaranteed duration.
Library management and, when needed, source recheck actions appear together above the library list.
Folder selection opens a wider, viewport-aware tree. Long folder names stay on one line and can be scrolled
horizontally; closing it with Escape or the close button returns focus to its trigger.
The **Rescan** choice in Catalog library offers **Quick** (default: reuse unchanged files) or **Deep** (re-read every
file) and explains stale-data scenarios and the extra work of a deep rescan. The Database panel offers **Quick rescan…**
and **Deep rescan…** per collection; each opens Catalog library with only that collection and the mode selected, and
the run still requires **Build catalog** and its confirmation. With a worker advertising `catalog.rescan-summary.v1`,
a successful run shows per collection how many unchanged files were reused, how many were read and how many missing
files were marked removed. Output help distinguishes the catalog database, catalog JSON, FLAC archives and conversion sidecars.
Forms expose conversion, catalog extraction, album and track duplicate reports, saved-catalog export and repair through a separately selected executable.
First-run Settings supports bounded executable discovery and choosing whether to load an existing backend
configuration or create an editable configuration from the backend's shipped template/defaults. Desktop connection preferences remain separate from the backend's
per-user or explicitly selected configuration file. Grouped settings edit backend-serialized values through
revision-checked worker operations; a save sends only the settings the user changed, and the backend preserves
comments/unknown keys (also inside nested objects; an edited list is replaced whole) and atomically saves validated
changes. Every backend setting appears on a tab (Library & paths, Scanning, Conversion, FLAC output, Lossy output, FFmpeg,
Repair, Duplicates, Performance, Logging) with a "?" tooltip describing its usage and impact; enumerated settings are dropdowns and the
repair categories are four dropdowns where container and decode offer only off/detect. Restore defaults confirms and
resets only the current page's draft, keeping other pages' edits; saving remains explicit. Backend values come from
the selected executable's built-in defaults without creating a query file or changing the actual config.
Library & paths resets the output root/source list without deleting folders; Backend connection clears its draft
paths, and Duplicate selection resets profiles/tuning/protected roots without changing existing report selections.
Operation forms prefill and send the selected input path, including a configured default; catalog inputs
remain distinct from audio-library paths. An unchanged output root is omitted from ordinary requests, while a changed
output override is sent. Duplicate review and SQLite import prefill the catalog directory produced
by a worker scan of the selected source.
Duplicate review also suggests a fresh report filename under the output root for each run. Manual path edits are
preserved; suggesting paths writes nothing.
Results are displayed only after an explicit search in the current Desktop session; the Find duplicates panel cannot
open an existing duplicate-results JSON file. The displayed heading shows the generated report filename and creation
time when recorded. Displayed results show, when recorded, each compared collection with its source folder, album and track
counts and albums in duplicate groups; older files say these details were not recorded. **Close results** unloads
the displayed results (the file stays on disk) without starting a search. Only one report is displayed at a time.
Desktop does not track or restore previous searches after restart. Unavailable or corrupt generated reports produce an
explicit error and leave Find available; rerunning Find is the only way to load replacement results.
Library & paths lists and edits every source's media name, folder and active state, with add/remove/browse controls,
compact responsive rows, a minimum-width path field and visible Enabled/Disabled switches.
Unknown entry members survive edits, and removing an entry never removes its source folder. Convert audio and
Build a catalog show **Libraries to process** checkboxes with each name followed by its path on one line.
Checks initially match saved enabled states, but session-only choices can temporarily include disabled libraries
without changing Settings. Pathless entries cannot be selected; no checked sources disables preview/start.
Entries sharing or overlapping a source root cannot be checked together, even when folder exclusions differ.
Only overlapping enabled defaults start unchecked with a notification; unrelated enabled collections stay checked.
Disabled overlapping entries do not deselect an enabled collection. Source selection never writes Settings.
New conflicting checks are refused with collection names and the shared folder. Main-process filesystem resolution
checks aliases and links; Windows comparison also normalizes case, separator and extended-path-prefix variants.
Unavailable folders cannot be selected, and batch preflight checks roots again before any worker starts.
Library & paths shows per-entry Settings notices for overlaps and unavailable folders, with technical details for
folder-check failures. Overlapping enabled pairs are warnings; disabled entries are informational and do not block
other sources. Run pickers label configuration notices separately from current-run selection warnings and saved-database
replacement notices. Missing unselected sources do not produce execution failures. Rechecking folders preserves valid
session choices, and unsaved Settings drafts do not alter the current run.
Catalog building distinguishes selected-source conflicts from saved-data conflicts: an overlapping saved catalog
may be replaced only after explicit confirmation listing names, roots and row counts, followed by a backup save
dialog. The warning states that the old collections' entire history/data, including paths outside the new root,
will be removed, including records in excluded folders. Replacement requires `catalog.replace.v1`, exact saved
IDs/generations and a backup; `catalog.replace-scoped.v1` is also required when folders are excluded. Included files
are reread, not reassigned from the old collection's cache. Saved selections and other sources' scopes remain unchanged.
Canceling confirmation or backup selection starts nothing.
Failure before database commit leaves saved catalogs intact; a post-commit optional export failure does not
undo the update. Each batch source commits separately. Ordinary Quick/Deep rescans retain their existing policy.
There is no separate manual source input. Add new sources in Settings. Selected sources run sequentially with
common options; conversion previews them all before confirmation, and changed choices invalidate that preview.
Failure/cancellation stops the batch without starting remaining sources or rolling back completed outputs.
Convert, repair and scan runs offer one **Pause** action. **Settings > Library work > Pause policy** saves album
(default) or track scope, also used by resumed/retried runs. Restore defaults is draft-only until explicitly saved.
Saving the policy writes only that Desktop preference; it does not reload backend configuration or discard unsaved
backend edits or session-only FLAC overrides. The pending pause message survives progress events, and a rejected IPC
request reports an error instead of pretending to pause. A pause arriving between sequential sources prevents the
next source from starting; the UI explains that unstarted sources need a new run because they have no worker job to
resume. Paused and interrupted runs appear under **Unfinished work** with Resume, Resume skipping problem files,
Retry failed items and Dismiss. Jobs refresh when the executable/configuration connection changes, as well as on
startup and after an operation. Jobs with unavailable output or recovery data remain visible without Resume;
after reconnecting storage, use **Refresh unfinished work**. Dismiss preserves outputs and explains when an
in-progress marker can still block a new run into the same folder. The panel hides during an active run and reappears
if work remains after completion or launch failure. Scan entries explain the repeated inventory check and reuse of saved results. If Resume reports
that output-shaping settings changed, Desktop offers **Resume with current settings…** as a separate confirmed
action; ordinary Resume never sends `acceptChanges` silently. Other page settings do not affect Resume, except the
error policy: if the page's policy differs from the job's saved one, Resume alerts with both and offers to resume with
the page's policy for this session, revert the page to the job's policy and resume, or cancel. Before a window closes or the app quits during work,
Desktop requests the saved pause policy, waits up to 20 seconds, then stops the worker and waits up to five seconds
if needed. If the operation cannot be made safe within those bounds, the window stays open. macOS can reopen the
main window, and operation events target the current renderer.
Checking for saved jobs is visible immediately at startup as a status line, not a button. New runs and recovery
actions cannot race an unfinished-work check or dismissal; both pending actions show status rather than silently
disabling buttons. **Notifications** beside the global status strip contains saved-job checks, recovery notices
and task errors in a bounded drawer outside the page scroller. Each job card appears there only when its owning
task is selected; other pages show a compact notice with **View** that opens that task. Opening notifications does
not move the page title or form; Close or Escape returns focus to the trigger. New errors open the drawer
automatically, and its count keeps outstanding notices discoverable when collapsed. Clearing the last notice,
including by resuming a job, closes the drawer automatically; it cannot be opened while empty.
A compact **Needs attention** row in the shared top panel highlights errors/exceptions, failed folder-selection
persistence or saved-job checks, and important recovery notices (interrupted, failed or unavailable jobs, automatic
problem-driven pauses, or changed output settings). It shows a severity icon, task context and a count for multiple
important issues. Clicking opens the existing Notifications drawer without changing pages. Closing the drawer leaves
the alert visible until its issues are resolved. Routine checks/saves, user-paused jobs, jobs running elsewhere and
dismissal confirmations do not trigger it.
Session notifications persist separately from settings and folder exclusions in a versioned Desktop-owned store.
Restart restores up to 50 notices with their details and original backend/configuration connection, leaves the drawer
closed, and shows important restored notices in the shared alert. A leftover active-operation marker becomes a recovery
notice and is cleared; saved jobs remain governed by the existing unfinished-work recovery. Other transient page and
selection state returns to its defaults, while saved preferences and folder exclusions use their existing persistence.
Refresh updates status only. Resume shows that saved progress is loading before processing continues.
The computer is kept awake while an operation runs.
Each selected source displays an asynchronous approximate audio-folder count, refreshed on load and source-path edits.
No audio is decoded, links are skipped, late results are discarded, and read errors are explicit instead of zero counts.
Convert audio offers **Existing output files** (stop if any already exist, convert only new and changed files, or replace existing
files), **Parallel jobs** (automatic or 1-16) and **When a file fails** (stop at the first failed file, record
failed files and continue, or continue but pause after a number of failures, 1-100000, default 10); the
latter two start from the saved `ParallelJobs`/`ContinueOnError` settings, and the confirmation lists the chosen
modes. Catalog library has an **Errors** section with **When a track cannot be read** (keep the previous catalog
unchanged, the default; publish readable tracks and record failures; or the same but pause after a number of
failures). When the selected collections have recorded unreadable tracks, **Tracks that could not be read** lists
them per collection (path, message, attempts, whether the previous record was kept); **Retry unreadable tracks…**
selects only those collections with Quick rescan and the record-failures policy for the user to start. Unfinished
work entries with recorded failed files can expand **Review N failed files** before **Retry failed files**.
**Write an album playlist (.m3u8)** starts from the saved `Playlists` setting. **Metadata sidecars** (None, Binary, JSON or Both) starts from the effective `MetadataSidecars` policy and format for the output format, marked "(from Settings)"; another choice applies to this run only and None is not offered when Settings require sidecars. The output format offers FLAC, MP3, Opus and AAC (.m4a); Opus and AAC show a **Bitrate** starting from `Tools.FFmpeg.Opus`/`Aac.BitrateKbps`. For lossy formats, **Already-lossy sources** (skip, copy unchanged, or transcode) starts from the saved `LossySources` setting and **ReplayGain** (off, track, or track and album) from `ReplayGain`, and **Split single-file albums using their cue sheet** from `SplitCueSheets`; for MP3 only, **Artwork size** (keep original size or fit within N px) starts from `Tools.FFmpeg.Mp3.MaxArtworkSize`. When `Conversion.Presets` has entries, a **Preset** list (Custom by default) fills the output format and its options from the chosen preset, resetting unspecified options to the saved settings; changing any of those options returns the list to Custom. The client sends the resulting explicit options, not the preset name. A run finishing with recorded file failures is reported as failed while its verified outputs remain.
Repair uses the same configured-library picker and sequential batching, with independent session-only choices and
per-library folder exclusions. **Use another folder** retains optional ad-hoc input. Scan tier/archive and MP3 quality defaults follow
the backend snapshot. Catalog groups its outputs under **Save to**: the **Catalog database (always saved)** is always
written (shown checked and disabled, required for Find duplicates), **Catalog JSON files** is optional, and
**Original FLAC metadata archive** (None, Binary, JSON or Both) starts from `Scan.ScanFlacMetadataArchives`, marked
"(from Settings)"; another choice applies to this run only and is never saved. Catalog exposes optional extraction groups under **Choose what to extract** for one run; duplicate-matching identity,
technical properties, normalized tags and structure remain mandatory, while signal measurements require integrity.
The form states that extracted records go to the required catalog database and optionally to Catalog JSON; original
FLAC metadata archives are separate. The worker client checks `catalog.group-overrides.v1` before sending non-empty
group overrides.
**Find track duplicates** and the Database panel's **Export** tab reuse the ready-catalog inventory and stable
library-ID picker. Selecting catalog roots that are identical or nested together is refused with an explanation,
without starting work. The **Database** panel groups all database actions in Overview (info, statistics, needs attention,
integrity check, backup), Collections, Export and Maintenance (optimize, restore with a safety backup) tabs. Its
**Collections** tab shows every database collection, including forgotten or unconfigured entries, with its
saved root, configured state, row counts, generation, last complete scan and overlapping roots. Removing a source from
Settings asks for confirmation and states that database records and the overlap reservation remain. **Forget** excludes
the selected collection from duplicate matching without releasing its root. **Delete saved data** requires a
generation-current selection and a SQLite backup chosen through a save dialog; the backend validates the backup before
removing database records. Non-forgotten collections also offer missing files, change source folder (the database is
relocated first, then the matching Settings path is updated), prune history (preview, then backup-gated run) and
rescan. Neither Settings removal nor catalog maintenance modifies source files or external exports.
Track duplicate reports compare stored whole-file hashes and verified decoded-audio hashes without reopening audio;
they use an editable JSON destination and never overwrite an existing report. Export writes the selected committed
catalog records into a new `catalog-export` output folder without rescanning audio. Saved
catalog export is launched from **Catalog library**, not a top-level navigation item. It supports CSV or JSON,
selectable technical/tag/structure/finding/verification groups, exact audio-format and finding-code filters, and a
read-only preview showing match counts, sample tracks and optional-group coverage. Preview writes nothing and does
not trigger a rescan; unavailable groups remain unavailable. The worker client checks `duplicates.tracks.v1` and
`catalog.csv-export.v1` before sending the base operations, and requires `catalog.export-options.v1` for configurable
export parameters.
Conversion/catalog failure details and saved unreadable tracks offer Quick repair for supported FLAC/MP3 tracks or
albums. Handoff selects the original source and exact relative targets, displays the original errors and suggests
reviewable checks without running work. Unknown errors suggest inspection, not fixes. The user can change categories
and target checkboxes; an empty targeted selection cannot broaden to a library. Clearing targeted scope requires
confirmation. Preview and Start repair remain separate reviewed actions. The worker must support `repair.paths.v1`
and explicit categories; unselected audio is not inspected or repaired, but companions may be copied unchanged.
Repair may optionally select a ready catalog for the same source folder and enter exact finding codes. The filter only
narrows candidate files; Repair freshly inspects them and catalog findings never authorize edits. The worker client
requires `repair.catalog-findings.v1` before sending the filter.
Settings tabs split their settings into titled sections. FLAC output holds the Sample rate, Bit
depth, Channels, Encoder, Existing FLAC files, Sources and decoding, Tags, Cue sheets and Artwork sections (with a link
to the Sidecars setting on Conversion); Lossy output holds the shared lossy options plus MP3, Opus and AAC; FFmpeg holds
the program, metadata probe and each format's resampler. Edits save grouped patches; clearing a map replaces prior tuning.
Settings hidden because the connected backend does not serialize them (an older backend without the 1.11.0 FLAC keys)
are not shown on the tab or in the Convert form.
When the output format is FLAC, Convert audio shows a **FLAC encoding** section with the same
sections, starting from the saved values. Changes apply to this session only: Desktop sends just the differences as
the worker `flac` object, lists them in the confirmation, never writes them to the configuration, discards the preview
when they change, and **Use saved values** clears them. The panel is not gated on the `convert.flac-settings.v1` feature
because the toolkit is bundled with Desktop.
Conversion/repair display previews and require confirmation; MP3 offers per-issue tag choices.
The bottom action bar keeps the current run, preview, search, save or primary database action visible while
the form scrolls. Operation pages summarize the selected libraries or collections and indicate folder exclusions.
Collection-specific actions and backup restore remain with their context.
Duplicate review is report-first. **Find duplicates** lists shared SQLite catalogs from the worker inventory.
Every collection starts unchecked on the first visit, regardless of its configured active state.
On Convert, Catalog, Repair, Find duplicates, Track duplicates and Export, the inline folder-scope control reads
**All folders** by default and shows the excluded-folder count when narrowed. Open it to expand a branch and
uncheck a folder to skip its entire subtree, or use **Include all** to reset that collection for that action.
Find duplicates shows this control beside every ready collection; check the collection to enable it.
This narrows only the search of saved catalog records, not the catalog itself.
The folder tree opens in a compact popover without adding rows to the collection list. Exclusions persist between
sessions in Desktop user data, separated by operation and collection identity, and are not part of the backend
configuration. If the source root changes, the picker starts with all folders included. Empty exclusions remove the
saved scope; all folders remain included by default, including newly added folders.
Catalog refreshes keep previously saved rows under excluded folders and do not replace full JSON exports.
Changing duplicate folder scope requires a fresh search; use an unscoped search for whole-album review copies.
Scoped results still allow checking and unchecking album candidates. The restriction disables only copying, with
a visible explanation to include all folders and search again; stale results remain unavailable for copying.
The list defaults to **Ready only**; unready collections remain disabled when revealed. The user selects a ready set,
then starts the search from the bottom action bar: **Not searched yet** offers **Find duplicates (N collections)**,
**Up to date** offers **Search again**, and out-of-date results offer **Update results (N collections)**.
Only that explicit action searches the selected library IDs, without rescanning audio.
Checkbox edits never start or cancel a search or report preparation; an in-flight search retains its submitted inputs.
Removing the last choice keeps the previous results visible and disables Find until a collection is selected.
The prior validated report remains visible while editing and during replacement, but review-copy actions stay disabled when its
selected-set/content/configuration identity differs from the current selection or the selection is empty.
An accessible status banner identifies results as not searched yet, searching, up to date, out of date, checking, or
unable to verify.
Out-of-date explanations identify selection, catalog-content, settings or backend/output-context changes; stale results
are dimmed and groups collapse by default. Collection rows mark catalogs included in the displayed search. The status
panel action shows the collection count and becomes **Update results (N collections)** when the displayed search is stale.
Workers without SQLite inventory support cannot search; there is no JSON-directory fallback.
Three visible availability buttons (**Ready only**, **Not ready**, **All collections**) show counts and the active
choice, applying immediately without an extra confirmation. Filtering never clears selections or changes results;
the summary shows the visible/total count. If no collection is ready, the list points to **Not ready** for details.
**Refresh collections** re-reads the shared catalog to refresh readiness; it neither
rescans audio nor changes or reloads the displayed results.
Initial readiness checking is visible immediately. The picker shows a collection as Ready only after
receiving its shared-catalog inventory record. Explicit searches show report-loading feedback. Find, catalog inputs
and review copies wait for inventory checks; ready collection checkboxes remain usable during
matching and report loading. Inventory failures remain visible even when the picker is unavailable and offer a recheck.
Navigation rechecks preserve the last report and private collection choices; late inventory responses cannot
replace the current connection's selection. Structured inventory progress shows current-stage counts and detail,
not whole-operation percentages; older backends remain indeterminate. Stop loading terminates the
active report reader or scoring and ignores late results without an automatic retry.
During replacement preparation a prior report stays visible but cannot open folders or copy albums; cancellation
leaves it unavailable until a new Find successfully loads its report.
A duplicate search only writes a new report file: it never copies, moves or
deletes albums and never re-sends earlier checkbox selections. Loading results or returning to Find preserves the
scroll position. A notice in the search form announces the available results and duplicate-group count below,
marking outdated results; **View results** scrolls to and focuses them only when activated. Users can also scroll manually.
Results appear in a separate **Results** panel below the search setup; its sticky header shows the group count, search
time, a freshness chip and **Close results**, and it shows an empty or searching state before results exist.
Navigation away during Find and edits to the next output filename do
not discard pending/loaded results; changing the legacy catalog path or backend connection does. Draft collection
changes preserve results and the submitted search identity. Advisory selection
errors leave validated groups available for manual review. Each matching album has
**Open folder** (each group **Open all folders**) to compare editions in the file manager; only albums of the current
report can be opened. To create review copies, the user selects albums and explicitly confirms **Copy selected for
review**: copies are stored under `<output root>/quarantine`. This action never moves or deletes source albums, and
every album in a group can be selected. The report remains visible and catalog data is unchanged.
Find stays beside the catalog and report paths. In the results, each group's **Copy selected for review in this group**
action stays with its album checkboxes; selections in other groups stay checked. The separate **Copy selected for review
across groups** action includes all checked albums, even when the group filter hides them.
After Find loads a validated report, Desktop auto-selection may pre-check candidates using a saved profile.
The first-pass scorer considers codec preference and report-backed metadata only. It pre-selects only when all direct
matches meet the confidence floor, track coverage is complete, album/artist and edition evidence agree, the candidate
has no unique or unverified companion files, linked files, or materially different matched-track audio profiles, and
the score margin is met. Ties, weak evidence, differing editions, user-data tags, changed track durations over
25 seconds and incomplete/currently changed track inventory remain for review. Clipping and sample-count findings
affect reported quality evidence; unknown data earns no points.
The collapsed group shows the number of albums currently **auto-selected for review**, separate from the direct-match
count. Hover the count or focus the help beside **Album matches**: a direct match is a pair the toolkit matched,
not a selection. Escape dismisses help without moving keyboard focus.
Expand the group to see checked candidates, manual overrides and why other matches need review.
Each suggestion includes its score tier and reasons. A persistent selection summary offers profile choice,
re-application, clearing auto-checks, group filters and per-group reset; manual edits are identified separately.
Profiles are stored in the versioned Desktop-owned `duplicate-selection-profiles.json`, separate from backend config.
The profile editor includes lossless/MP3/neutral preference, confidence floor, score margin, external-cover preference
and protected roots. Suggestions never copy, move or delete albums; users can change every checkbox and must separately
confirm each copy. Originals remain unchanged.
The toolkit CLI/menu remains without automatic ranking.
The whole list collapses, and individual groups start collapsed. Each group has an independently expandable
side-by-side file comparison with direct-pair selection. **Match evidence & differences** shows the matcher's
reported signals plus report-snapshot tag/audio differences grouped by track, with a value column per album. It also
lists unpaired tracks and differing or album-only companion files; unavailable evidence stays explicitly unknown.
Tracks use the backend's pairings, including reordered filenames and unpaired tracks. Recursive reports include all
nested folders, nested CD/bonus metadata (aligned
by relative path, explicitly not matcher evidence), and SHA-256 content differences for artwork/companion files.
Links are listed but not followed; old reports show that recursive details require rerunning Find.
Each track expands to full, highlighted tag/audio differences, missing/empty values, native tag frames/encodings,
artwork type/MIME/dimensions/bytes, integrity findings and stored hashes. Equal fields can be revealed; unknown
values never count as equal. Probe-time metadata and scan-time evidence are labelled separately, with stale-track
warnings; automatic selections are advisory, profile-based pre-checks. Collapsing does not clear selections.
Without an output root no report path is suggested; choose a new output report filename to review the matches in the app.
Every operation, preview and review copy uses the same fixed two-row status strip: estimated overall percentage,
measured phase counts/timing, then current activity and an ellipsized filename. The overall bar is the only graphical
progress indicator except for repair or conversion files that remain displayed for at least five seconds and have a
fresh measured decode or encoding fraction. These show an inline file bar and percentage. Hover or focus reveals full
detail/path; long names never grow the strip.
**View logs** and the stop action (while running) stay beside it. Older backends show explicit unavailable/indeterminate
progress rather than guessed percentages. Elapsed time can advance while real work counts pause; 100% requires success.
Catalog preparation shows that saved records are loading instead of reporting an unmeasured 0%.
Logs open on demand in a same-window overlay or a separate log window; long lines scroll horizontally at a readable
monospace size. Both views show the latest 200,000 characters for the current or most recent operation.
Logs never open automatically; previews and failures point to them from the status message.
Failures also show a dedicated panel in Notifications with the backend's actual errors, full affected paths and known
resolution steps. The panel appears only while its owning task is selected. Elsewhere, a compact notice in the drawer
names the task and links back to its details; the global status strip also offers a return action during active work.
FLAC session-setting groups have full-width clickable headers, visible chevrons, Expand/Collapse hints and distinct
expanded, hover and keyboard-focus states. Edited counts stay visible while collapsed; opening groups never saves
or changes settings.
An interrupted conversion can offer **Choose another output folder**: selection preserves previous output and
requires a fresh preview before running. Source-state errors instead explain how to inspect the selected source;
the app never deletes source files or clears conversion markers. Older workers expose retained raw diagnostics
rather than an invented cause.

## Entry points
- `apps/desktop/desktop/main.mjs` launches/manages the Node client.
- `apps/desktop/renderer/src/App.tsx` owns user interaction.
- `packages/worker-client/src/index.ts` owns process/protocol communication.
- `apps/desktop/desktop/album-folders.mjs` allows opening only albums of the latest validated duplicate report.
- `apps/desktop/renderer/src/duplicateReview.mjs` and `configurationEditor.mjs` hold the duplicate request/selection
  rules and the settings patch logic as UI-independent, unit-tested modules.
- `apps/desktop/renderer/src/configurationFields.mjs` holds the Settings tab layout and each setting's control, allowed
  values and tooltip text (unit-tested for coverage).

## Design and knowledge
- [DESIGN](../../DESIGN.md): interaction contracts and independent delivery.
- [UI-K-010](../knowledge/UI-K-010-keep-duplicate-review-copy-only.md): profile suggestions remain advisory; review
  copies require explicit confirmation and never change source albums.
- [UI-K-006](../knowledge/UI-K-006-keep-run-source-choices-private-to-the-session.md): temporary batch scope must not
  mutate persistent library defaults or restrict temporary inclusion to saved enabled libraries.
- [UI-K-003](../knowledge/UI-K-003-use-work-driven-estimates-rather-than-simulated-progress.md): overall estimates
  communicate uncertainty rather than simulating progress.
- [Public worker protocol v1](https://github.com/guyker/AudioLibraryToolkit/blob/main/docs/api/worker-protocol-v1.md):
  external capabilities, not private backend code.

## Acceptance checks
- [x] Conversion error handoff selects only the original failed FLAC/MP3 track without starting work or changing
      Settings/Convert source choices. Catalog unreadable-track handoff supports album scope and suggested checks.
      Empty target selection disables preview; reviewed preview/run preserve `repairPaths`.
- [x] `npm run test:notifications-ui --workspace @audio-library/desktop` checks notification placement,
      owning-task navigation, automatic error display, bounded layout at 1360px and 760px, Close/Escape focus
      return and FLAC disclosure cues without saving settings. It also checks the compact shared priority alert,
      cross-page error context, opening/focusing the drawer, important recovery states, routine-activity exclusions,
      multiple-issue counts and disappearance after resolution.
- [x] Hidden Electron configuration smoke exercises full library edits, names/paths/on-off display, private source choices,
      sources, grouped saves, numeric FLAC depth, map clearing and configured scan/MP3 defaults; compact rows align
      at wide widths and wrap without overflow at the minimum supported window width.
- [x] Settings groups fill the available page width, staying on one row when space permits and wrapping without
      horizontal scrolling or clipped labels on narrower windows. Settings fields retain their readable maximum width.
- [x] Long Library & paths and Catalog library pages have one content scrollbar with no outer-document overflow.
      Save and Build catalog stay visible and aligned with the content as it scrolls, including in narrow and zoomed windows.
- [x] Restore cancellation and backend-read errors preserve drafts; successful restoration keeps other pages'
      edits and writes nothing until Save. Library reset clears configured paths, and profile/connection resets
      remain draft-only.
- [ ] Convert sends `update`, `overwrite`, `jobs`, `continueOnError` (plus `maxErrors` for Pause after N), `playlists`, (lossy targets) `lossySources`, `replayGain` and `splitCueSheets`, (MP3) `maxArtworkSize` and (Opus/AAC) `bitrate` from the run options without changing Settings.
- [ ] Catalog sends `continueOnError`/`maxErrors` only for a non-stop error policy; recorded unreadable tracks are listed for the selected collections and Retry preselects them without starting a run.
- [x] Metadata sidecars: an untouched choice sends nothing; Binary/JSON under a `disabled` policy sends `metadataSidecar`; None is absent under `required` (`test/metadata-sidecar.test.mjs`).
- [x] FLAC session overrides: editing the "FLAC encoding" section sends only the changed values as `flac`,
      lists them in the confirmation, invalidates the preview and never changes Settings; **Use saved values** sends no
      `flac`; the panel is absent for other targets (`flacOverrides.mjs` unit tests and the configuration UI smoke).
- [x] Convert/Scan have only configured sources; no checked sources blocks preview/start. Checkboxes initialize from
      saved states but allow private temporary overrides, including libraries disabled in Settings.
- [x] Multiple checked sources appear in conversion preview and execution batches and scan batches without saving
      configuration. Changing selection invalidates previews. Source names/paths share a line.
- [x] Adding an enabled collection with an existing root rechecks selected conflicts even when the unique path list
      is unchanged; conflicting entries start unchecked and Settings is not rewritten.
- [x] Background estimates refresh after path edits while controls stay responsive, ignore stale results and display
      read errors. Generated filesystem tests cover audio-folder counts, empty/missing sources, links and cancellation.
- [x] Batch tests preserve sequential order/options, stop on failure/cancellation and retain diagnostics. Generated
      real-backend checks preview, convert and scan two inactive configured sources without changing config/source audio.
- [x] Worker-client tests parse `job`, `pauseRequested` and paused completions, filter unfinished-work records and
      deliver a pause control line only after `started`, keeping the paused result's `jobId`.
- [x] A pause received at a source-completion boundary prevents the next batch source from starting
      (`source-batch.test.mjs`).
- [x] Saving Library work changes only the pause preference; UI smoke keeps backend drafts and session FLAC
      overrides, and does not reload unfinished jobs as a side effect.
- [x] Changing the backend connection refreshes unfinished work in the renderer UI smoke.
- [x] Window-close shutdown waits for pause/stop completion within bounded intervals; lifecycle tests cover safe close
      and macOS window recreation.
- [x] A changed output-shaping configuration exposes a separately confirmed Resume path that sends `acceptChanges`;
      the renderer helper and configuration UI smoke cover the detection and request.
- [x] A page error policy that differs from the saved job's is reviewed before Resume: applying it sends a
      session-only `continueOnError`/`maxErrors`; reverting restores the page and sends no override. Covered by
      `resume-error-policy.test.mjs` and the configuration UI smoke.
- [ ] Pausing a conversion shows Paused; after restarting the app, Unfinished work lists it and Resume completes it.
- [ ] The real-executable `test:pause-ui` harness passes conversion/catalog Pause and Resume, forced-stop recovery,
      and saving the pause policy through the actual renderer/preload/main IPC path.
- [ ] Opening reported Windows folders normalizes slash/namespace forms for the shell without widening report authorization; failures include the path and recovery advice.
- [ ] Recursive reports show nested CD/bonus metadata and hash-based artwork/companion differences; old reports never imply recursive coverage.
- [ ] Failed conversion/configuration shows actual backend error details without opening logs. Known interrupted-output
      failures offer another-output selection; selection itself does not run or modify files and invalidates the preview.
- [ ] A catalog run refused by the mass-removal safeguard offers **Confirm catalog update**; after confirmation only
      the refused source reruns with one-off `allowMassRemoval: true` and its folder exclusions. Log wording alone
      never offers this authorization. Resuming the refused job offers the same confirmation for that job, and a
      pending confirmation is discarded after a backend, configuration, output or database change.
- [x] Client tests reject malformed recovery/diagnostic fields, preserve diagnostic messages and accept legacy workers.
- [x] Error-panel rendering retains Unicode paths, displays remediation, escapes raw diagnostics and hides unsupported
      recovery actions.
- [x] Checking for a config update never applies it without confirmation. A current file or cancelled
      prompt is left alone; confirming a matching check sends its revision and refreshes the editors.
- [x] `npm test` and `npm run build` succeed without backend source.
- [x] An unpacked Windows package includes the renderer and Node client but no native toolkit executable or
      toolkit FFmpeg SDK/tools.
- [ ] Setup selects a separately installed executable; missing/incompatible executables are explicit errors.
- [ ] Discovery accepts only executables that answer the supported worker handshake and never scans the full disk.
- [x] Packaged discovery never probes the repository build output; that candidate is limited to unpackaged development.
- [ ] Reading or validating a missing config creates nothing; saving edits from its `"missing"` snapshot creates a
      built-in-default config without a backup, while explicit Create uses the template when available and refuses overwrite.
- [ ] Default creation uses the backend template, leaves library/output paths unset, and refuses to overwrite a file.
- [ ] Invalid edits and stale revisions leave the backend configuration unchanged; comments and unknown keys survive saves.
- [ ] Backend settings are grouped and validated by the worker; catalog and audio-library source paths stay separate.
- [x] Every serialized backend setting is on exactly one Settings tab with a tooltip; enumerated settings are
      dropdowns, and the Repair tab cannot send `fix` for container or decode.
- [x] Duplicate/import catalog inputs default to the selected source's scan output; duplicate reports get unique
      output-root filenames without creating files. Refreshing defaults does not replace manually edited paths.
- [ ] Conversion/repair require preview then execute.
- [x] Same-root and nested enabled defaults start unchecked with an explanation; disabled overlaps do not deselect
      enabled sources, and unrelated enabled sources remain selected. Conflicting checks are refused.
      Switching collections never saves Settings. Equivalent Windows path spellings are compared.
- [x] Missing disabled folders generate Settings notices, not run-selection or execution failures. Library & paths
      shows per-entry overlaps and unavailable folders. Rechecks preserve session choices and Settings drafts stay separate.
- [x] Catalog replacement lists affected collections/counts and warns about data outside the new root and excluded
      folders; declining confirmation, canceling the backup dialog or an incompatible worker starts no worker.
      Saved exclusions are passed to replacement and remain available for ordinary rescans.
- [x] Batch routing passes replacement IDs/generations and backup only to the corresponding catalog source and refuses
      using one saved collection as a replacement target for multiple sources.
- [x] Review copies send only explicitly selected album paths, require confirmation and never modify source albums.
- [x] The action-bar search (**Find duplicates**, **Search again**, **Update results**) sends no quarantine paths and its confirmation says no album is copied, moved or deleted;
      the report stays visible after a run and after a review copy.
- [ ] Catalog inventory shows ready SQLite catalogs as selectable and other catalogs as disabled with a reason;
      all collections initially remain unchecked, including active ready ones.
- [x] Saved collection management lists forgotten/unconfigured database rows, explains root overlaps, confirms that
      Settings removal retains catalog data, distinguishes forget from permanent removal, and requires a backup for
      deletion without modifying source files or external exports.
- [x] Ready only is the default; counted availability buttons apply immediately, preserve selections across filters
      and navigation, and explain empty ready/not-ready views without changing catalog files or starting work.
- [x] Collection selection changes do not search, cancel running work or clear previous groups; explicit Find sends
      only the final selected set. Empty selections disable Find and copies. Draft edits during a run do not change
      its submitted inputs or authorize copies against a different report.
- [x] Duplicate results show freshness and collection provenance; stale results explain selection/catalog/settings
      changes, dim and collapse, disable copies, and expose an explicit count-labelled update action. Generated reports
      retain their filename, creation time and collection context; there is no saved-file loading control or preload API.
- [ ] Report authorization distinguishes selected library ID sets and committed generations. Unsupported workers
      cannot search or copy from an export folder.
- [x] `catalog-inventory-ui.test.mjs` exercises the actual renderer with deferred inventory/report responses:
      immediate checking without fallback, initial/refresh errors and recovery, unsupported-backend refusal,
      unchecked ready-only choices, explicit searches, cancelled report preparation, navigation preservation,
      disabled actions during checks and late inventory responses after connection changes.
- [x] Find completing while another page is open retains its groups when returning to duplicates; changing the next
      report filename does not clear reviewed results (`test:duplicate-ui`).
- [x] Initial/replacement results and returning to Find do not scroll automatically; the availability notice shows
      the group count and **View results** alone scrolls to and focuses the results below the sticky status strip.
- [x] A generated real-worker Find displays groups through main/preload/renderer IPC; renderer reload starts with no
      results or selected collections, and a new explicit search creates a report without replacing the old JSON.
      Checkbox edits do not search; failed Find preserves the report and generated source audio (`test:duplicate-worker-ui`).
- [x] **Open folder**/**Open all folders** open only existing directories of albums in the latest validated report;
      other paths are refused. No duplicate-review action moves or deletes source albums.
- [x] Copy for review names `<output root>/quarantine`, needs an output root, sends only selected album paths with
      `duplicateSelectionAction: "copy"`, requires explicit confirmation, and leaves every source album unchanged.
- [ ] Default profile only pre-checks complete, same-edition strong/exact matches whose score margin is met; ties,
      incomplete evidence, protected candidates and unique candidate companions remain unselected for review.
- [ ] Per-album explanations show the quality tier and rule evidence; manual edits remain distinguishable, clearing
      automatic checks preserves manual choices, and applying a profile over manual edits requires confirmation.
- [ ] Profile settings are versioned and validated in a separate Desktop user-data file; malformed settings fail
      explicitly rather than silently reverting to defaults.
- [ ] Copying shows auto-suggested vs manually selected counts and still uses separate confirmation.
- [x] Group-list/group/track disclosures collapse independently; checked albums remain checked when reopened.
- [x] Generated reports with 25-500 groups open within the 3 s benchmark budget. Load-time renderer tasks, main
      event-loop delays and frame gaps stay below 100 ms; profile, filter, expand, checkbox and list-reopen actions
      stay below 100 ms including paint. Wheel scrolling traverses the whole list in both directions, collapsed
      and with first/middle/last comparisons expanded, with p95 frame gaps below 40 ms and worst gaps below 100 ms
      (`test:duplicate-scale`). These are measured regression budgets, not a guarantee for every machine or report.
- [x] Loading/preparing reports exposes a status and disables conflicting selection/copy actions; changing the input
      discards late results. Background validation retains malformed-report errors and folder allow-list safeguards.
- [x] Comparison uses direct track pairings, retains unmatched tracks and highlights missing/empty/different tags
      without treating unknown technical or scan evidence as known-equal.
- [x] Legacy reports remain selectable/openable and explain how to obtain detailed comparison; malformed optional
      detail fields fail report validation explicitly.
- [x] After **Create with backend defaults** every JSON editor shows the file's value; a save sends only changed keys and
      leaves comments, unknown keys and layout unchanged.
- [ ] Stopping/failed work never displays unverified success or promises rollback.
- [x] No docked console; the fixed two-row status strip shows structured progress, **View logs** and **Stop**.
- [x] Presentation/protocol tests cover measured counts, unknown totals, legacy fallback, filename/full path,
      phase ETA, coarse unknown-total estimates (`~N% estimated`, `~` ETA) and failure/cancellation without simulated progress; conversion fractions never produce a second bar,
      while long repair items display a measured fraction.
- [x] **View logs** opens an overlay (Escape/backdrop close, copy, follow latest); **Open in new window** shows the same
      operation log in a single auxiliary window that closes with the main window. Logs never open automatically.

## Known limitations
- Embedded artwork comparisons use scan-time descriptors, not thumbnails or image-content verification.
  External artwork/companions use current file SHA-256; identical images with different encodings remain different
  files. Nested track rows do not affect duplicate confidence. Reports larger than 256 MiB are refused; run Find on
  a smaller library folder. Size and processing cost depend on tracks, tags and editions, not just group count.
- Experimental client; packaging and window smoke checks depend on a supported host.
- Backend/native prerequisites must be installed separately.
- Electron's bundled Chromium media-codec runtime is separate from the toolkit's FFmpeg SDK/tools.
- Textual previews are not persisted plan tokens.
- Review copies do not update catalog JSON or databases; source albums remain in place.
