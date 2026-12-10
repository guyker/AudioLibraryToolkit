# Desktop client design

## Purpose and ownership

An optional, independently built Electron/React client for an installed AudioLibraryToolkit executable.
This module owns presentation, preferences, dialogs, user confirmation, progress display and desktop packaging.
The [worker protocol v1](https://github.com/guyker/AudioLibraryToolkit/blob/main/docs/api/worker-protocol-v1.md) is the external contract; backend private source/headers and
console wording are not APIs.

## Components and flow

| Component | Location | Responsibility |
|---|---|---|
| Renderer | `apps/desktop/renderer/src/App.tsx` | Operation forms, previews, results, tag choices, settings editors, saved-catalog management and duplicate review; request/selection and settings-patch rules live in UI-independent `duplicateReview.mjs`, `catalogOperations.mjs` and `configurationEditor.mjs`; the Settings tabs, control types, allowed values and tooltip text for every backend setting live in `configurationFields.mjs` |
| Duplicate comparison and suggestions | `apps/desktop/renderer/src/DuplicateGroups.tsx`, `duplicateComparison.mjs`, `duplicateAutoSelect.mjs` | Lazy, collapsible group/pair/track presentation; report-only scoring and pre-check suggestions with per-album explanations |
| Preload | `apps/desktop/desktop/preload.cjs` | Narrow context-isolated bridge |
| Main process | `apps/desktop/desktop/main.mjs`, `duplicate-selection-profiles.mjs`, `folder-scopes.mjs` | Settings, versioned Desktop-owned selection profiles and folder scopes, catalog inventory and maintenance, native dialogs, report validation, album-folder opening (allow-list in `album-folders.mjs`) and operation lifecycle |
| Duplicate report reader | `apps/desktop/desktop/duplicate-report-reader.mjs`, `duplicate-report-worker.mjs` | Background file parsing/validation, one validated snapshot and bounded group transfers to the renderer |
| Worker client | `packages/worker-client/src/index.ts` | Node child-process launch, request/event validation, completion and cancellation |
| Source batches and estimates | `apps/desktop/desktop/source-batch.mjs`, `album-estimates.mjs` | Sequential Desktop-only source batches and asynchronous read-only album-folder estimates |

```mermaid
flowchart LR
  R[React renderer] --> P[Preload bridge]
  P --> M[Electron main]
  M --> C[Node worker client]
  C -->|versioned JSON Lines| E[Installed toolkit executable]
```

The renderer has no Node integration; context isolation and sandboxing remain enabled. The main process controls
process/file access. Only one operation runs at a time. Backend paths come from user settings, never from a required
relative backend source/build location. The client package imports Node APIs, not Electron or React.

## Interaction contracts

Desktop connection preferences persist in Electron's user-data directory as `ui-settings.json`, separately from
backend configuration. A one-time migration preserves the previous `@audio-library/desktop` settings location.
First-run Settings can discover a compatible executable by its worker handshake, load an existing backend config,
or explicitly create one from backend defaults. Blank config path means the backend's default per-user `config.json`.
Discovery checks executable/resource locations, the process working directory and `PATH`; only unpackaged development
builds also check the repository's `out/build` candidate, so packaged discovery has no build-tree dependency.
Reading or validating a missing config creates nothing. Saving edits from a missing snapshot creates a config from
built-in defaults without a backup; explicit Create uses the shipped commented template when available and refuses
to overwrite an existing file. Replacing an existing config retains a `.bak` recovery copy, and revision conflicts
require a reload. Grouped tabs expose all backend-serialized settings across the full available page width and wrap
only when needed, keeping every full group label visible without horizontal scrolling. Settings fields retain a
900px maximum width independently of the tabs. Each setting has a descriptor in
`configurationFields.mjs` that picks its control (checkbox, number with bounds, dropdown for enumerated values such as
`ScanTier` and `TagIssueResolution`, JSON for lists/objects) and a "?" tooltip explaining its usage and impact; the
Backend connection buttons carry the same kind of title text. `RepairCategories` is edited as four dropdowns
(`metadata`, `integrity`, `container`, `decode`) and offers `fix` only where the backend accepts it, so the UI cannot
send the rejected `container`/`decode` = `fix`. `MetadataSidecars` likewise uses dropdowns: `Format` (binary, JSON or
both) and the four per-target policies. A new backend setting must be added to the groups and descriptors; a
unit test fails when a setting has no tab or no tooltip. Settings the backend does not serialize (for example keys
added by a newer backend than the one connected) are not shown. Load, create and save all
rebuild the editors from the snapshot the backend returned, and a save sends only the settings the user changed. The
backend preserves comments and unknown keys, merges nested settings objects member by member, replaces an edited list
as a whole (comments inside that list are lost) and remains responsible for validation and safe file replacement.
For config `1.2.0` and later, `configurationEditor.mjs` translates editor leaf names into the functional groups in the
returned snapshot, retaining compatibility with older flat snapshots. The FLAC output tab exposes the typed FLAC
policies in titled sections, Lossy output the MP3/Opus/AAC profiles, and FFmpeg the program, probe and per-format
resamplers; analysis settings live on Scanning and allowlisted integer encoder-option maps stay JSON editors (an empty map
replaces earlier tuning). Convert audio's session-only **FLAC encoding** section (`flacOverrides.mjs`) reuses the
FLAC field descriptors, compares each value with the saved one and sends only the differences as the worker `flac`
object; it never writes the configuration. Its **Metadata sidecars** choice (`metadataSidecar.mjs`) defaults to the
effective `MetadataSidecars` policy and `Format` for the target (labelled "from Settings"), omits None when the policy is
`required`, and sends `metadataSidecar` only when the run differs from Settings. `LibraryEditor.tsx` edits every source's active state, media name and folder, supports
add/remove/browse, and preserves unknown per-entry members. Compact rows keep the name and a minimum-width folder
field on one line when space permits, wrap on narrower windows, and show a labelled Enabled/Disabled switch.
The workbench contains positioned form text so it scrolls without making the outer window scroll. The bottom
action bar reserves the same native scrollbar gutter without drawing a scrollbar of its own. Primary run, preview,
search, save and database actions remain visible and aligned with the form. Record-specific actions and backup
restore stay beside the records or explanations they apply to.
The status strip and **Notifications** control live above the independently scrolling page; the page badge
describes only that page's last task. Notifications opens a bounded, independently scrollable drawer without
moving the page title or controls. App-wide folder-selection state, saved-job checks, recovery notices and
task errors live there instead of stacking below page titles. Full job cards and failure details remain scoped
to their owning page; elsewhere the drawer identifies their task and links to it. Its count includes outstanding
notices and saved jobs. New errors and settings-change recovery prompts open the drawer automatically; Close or
Escape collapses it and returns focus to the trigger. Clearing the last notice (including when resuming a job)
automatically closes the drawer, returning focus only if it was inside; an empty drawer cannot be opened.
Field validation stays beside the affected control.
A compact priority alert occupies its own row in the shared status header only while important notices remain.
It summarizes the first issue with its owning task, an error/warning icon and the important-issue count when multiple
issues remain. Errors include task/launch exceptions, folder-selection persistence failures and saved-job discovery
failures; recovery warnings include changed output settings, interrupted/failed/stale jobs and automatic pauses caused
by storage or failure limits. Routine loading/saving, user-paused jobs, jobs running elsewhere and dismissal confirmations
stay in the drawer without promoting themselves to the alert. Clicking the alert opens and focuses the same drawer
without changing pages. Closing the drawer does not dismiss the alert; resolving its last important issue removes it.
FLAC session-setting sections use full-width disclosure headers with a visible chevron, Expand/Collapse hint,
hover/focus treatment and a distinct expanded state. Edited counts remain visible while collapsed; opening a
section changes no setting.
Removing a row changes configuration only.
Before removing a source entry from Settings, the renderer explains that its database records and saved-root reservation
remain. All database actions live in the **Database** panel (`DatabasePanel.tsx`, rail Data › Database), with
Overview (database info, statistics, integrity check, backup and needs-attention items), Collections, Export and
Maintenance (optimize, restore) tabs. Database operations require the worker's `database.maintenance.v1` feature.
The Collections tab consumes the enriched `listCatalogs` inventory, including rows no longer
configured and forgotten rows. It offers reconnect, forget and permanent deletion separately; non-forgotten rows also
offer missing-file checks, change source folder (relocate), prune history (preview, then backup-gated run) and Quick/Deep
rescan (navigation that preselects the collection and `fullRescan`; it never starts a run by itself). The renderer collects
`completed.catalogSummaries` per request across source events and shows them after a successful catalog run.
Relocation is applied by the worker to the database only; after success the renderer updates the matching Settings
source path. Restore asks for a safety-backup path for the live database. Forget requires the
displayed generation and removes the collection from matching without releasing its root; delete requires a native
SQLite backup destination and sends the selected generation to the worker. The backend validates the backup and
performs the permanent removal, so renderer state is refreshed from inventory after each successful operation.
Neither action deletes source files or external JSON/archive exports.
**Restore defaults** confirms and resets only the current Settings page's draft; it never saves automatically.
Operation forms reuse the keyboard-focusable "?" help used by Settings. Help explains the purpose, useful
scenarios, processing cost and output/source consequences of non-obvious choices; it is supplemental to visible
safety warnings, not a substitute. Controls reference their explanations with `aria-describedby`; help buttons
sit outside field labels so opening help cannot toggle a checkbox. Hover, focus or click opens help, and Escape
dismisses it without moving focus. Catalog help distinguishes incremental record reuse from forcing a fresh
read, and distinguishes mandatory SQLite publication, optional catalog JSON and original FLAC metadata archives.
Backend pages read the selected executable's built-in defaults using the public missing-config read contract with a
unique nonexistent system-temp path; neither the real configuration nor the query file is created or changed.
Other pages' unsaved edits are retained. Library & paths clears the output root and all source entries, without
deleting folders. Backend connection clears only the executable/config-file draft paths. Duplicate selection
restores the Desktop's default profiles, including tuning and protected roots, without changing report selections.
Each reset still requires the corresponding explicit Save action.
In Backend connection, **Check for configuration update** calls the
selected worker for the loaded file. A matching path and revision plus explicit confirmation are required
before migration; the returned snapshot refreshes the editors. An unavailable capability or stale revision
is an error, not an up-to-date result. The client never invokes Python or edits the file itself.
Convert audio, Catalog library and Repair metadata lay their forms out as titled sections (`FormSection`: heading and
one-line purpose on the left, controls on the right, stacked below 1180px), for example Libraries, Output, Format,
Processing, FLAC encoding, What to read, Save to and Repair rules. Each operation's primary button names its action
(**Start conversion**, **Build catalog**, **Start repair**) after **Preview plan** where a preview is required.
Convert audio and Build a catalog show configured libraries as **Libraries to process** checkboxes, with name followed
by path on one line (long paths ellipsize with full text on hover). Initial checks follow saved enabled states.
Checkbox changes are private to the session, survive navigation and do not write configuration; even a library
disabled in Settings can be checked temporarily. Missing paths cannot be selected, and removed paths never run.
Source roots are resolved in the main process before selection is enabled. Same-root and parent/child collections
cannot be selected together, regardless of folder exclusions. Startup checks consider enabled defaults, not all
configured definitions: every member of an overlapping enabled group starts unchecked with an explanation;
unrelated enabled sources stay checked. A disabled overlapping entry does not deselect an enabled source.
Rechecks preserve session choices unless selected roots now overlap. Settings is unchanged. Subsequent conflicting
checks are refused with both collection names and the shared folder. Windows root comparison normalizes case,
separator, trailing-separator and extended-path-prefix variants; filesystem resolution also accounts for directory
links and aliases supported by the host. Unavailable sources cannot be selected. Main-process batch preflight
resolves and checks all submitted roots again before any worker starts.
Library & paths displays per-entry Settings notices for overlapping definitions and unavailable folders, including
disabled entries. Enabled pairs are flagged as conflicting defaults; disabled entries are informational. Folder checks
follow the current Settings draft, ignore stale asynchronous responses and expose technical failure details separately.
Run pickers summarize configuration issues under **Settings notice**, separately from **Current run selection**
warnings and **Saved database** replacement notices. Missing unselected entries do not generate run-selection alerts or
execution failures; an unavailable selected source remains ineligible. Only actual operation failures use the operation
failure panel.
Catalog building separately inspects current saved collections, including forgotten or disabled ones. A conflicting
saved root does not prevent selection: Build catalog offers explicit whole-collection replacement, listing affected
names, roots, albums and tracks. It warns that all old data/history, including paths outside a nested new root, will
be removed. Every replacing source requires a separate new backup destination and `catalog.replace.v1`; the worker
receives exactly the confirmed IDs/generations and validates/creates the backup. Replacement respects saved folder
exclusions and rereads included files rather than transferring cached rows. The confirmation warns that all old data,
including excluded folders, is removed; scoped replacement requires `catalog.replace-scoped.v1`. Declining or canceling
backup selection starts nothing. Saved exclusions and ordinary non-replacing sources' scopes stay unchanged.
A saved collection cannot be replaced by two sources
in the same batch. Each source commits independently; cancellation/failure before its commit retains its previous
catalogs, while optional export failures after commit do not undo replacement. Ordinary Quick/Deep rescans are
unchanged. Deselecting sources never deletes data; conversion, repair and read-only catalog operations never transfer
database ownership. Saved-catalog pickers also refuse overlapping selected roots.
Folder exclusions persist in a separate versioned `folder-scopes.json` file under Electron's user-data directory,
never in backend configuration. The store is loaded before operation actions are enabled and is exposed only through
narrow preload methods. Each scope is keyed by backend-config path, operation, stable library/collection identity and
source root; a changed root therefore starts with all folders included instead of inheriting stale exclusions.
Exclusions are relative paths, so newly added folders remain included. Empty selections remove their stored entry.
Writes are serialized and atomically replace the store; load or save errors stay visible and block starting an operation
until the saved selection can be read or the pending change retried. Temporary library/collection checkboxes remain
session-only.
Session notifications persist separately in versioned `session-state.json` under the same user-data directory.
The store keeps up to 50 notifications with their details and original backend/configuration connection, and writes
updates through a serialized atomic replacement. On restart, the Notifications drawer stays closed and the current
page and other transient UI choices use their defaults; restored notices remain visible in the shared priority alert
when important. If an operation marker remains after shutdown or a crash, startup adds a recovery notice and clears
the marker; backend unfinished jobs continue to be recovered by their existing job workflow. Invalid saved state is
quarantined and reported rather than silently discarded. Persistent Desktop/backend preferences and folder exclusions
are independent of this session snapshot.
With no selected source, preview/start is disabled. Convert/Catalog ad-hoc sources must be added in Library & paths.
Repair uses the same configured picker, sequential batching and per-library folder exclusions, with independent
session-only source choices. **Use another folder** preserves ad-hoc repair without changing Settings.
Desktop `inputPaths` is not a worker-protocol field: main dispatches one ordinary explicit-input request per selected
source, sequentially, with common options and output root. Conversion previews every selected source before one
confirmation listing the sources; changing selections/options/configuration invalidates the preview, including
changes during preview. A batch stops on its first failure or cancellation, preserving completed outputs without
rollback; remaining sources are not started. Exception: a conversion or catalog run with `continueOnError` whose source finishes with
recorded file failures (status `failed` with an exit code) continues with the next source, and the batch reports
`failed` with the count of such sources. A paused source also stops the batch; later sources are not started and
are not part of the backend job, so the user reruns them after resuming. The error-policy choice maps to protocol
fields only: Stop sends `continueOnError: false`; Continue sends `continueOnError: true`; Pause after N sends both
and `maxErrors`. The catalog page reads unreadable tracks with the database action `catalogFailures` for the selected
collections and refreshes it when a run ends; its retry only preselects those collections with a quick rescan and
the continue policy, and the user starts the run. Source-index labels and per-source progress resets distinguish the current
worker; the batch's estimated overall fraction weights each source equally, while logs retain the source headings.
Only the aggregate successful result completes the batch.
Selected rows display approximate album counts from asynchronous directory enumeration, refreshed on app load and
debounced saved/draft source-path changes. Counts are audio-containing folders, not tracks; enumeration stops beneath
each such folder, reads no audio contents, never writes and does not follow directory links. Disc folders can count
separately. Estimates are advisory, never preflight or authorization. Missing/inaccessible sources show an explicit
unavailable state with the reason, not zero. Superseded scans are cancelled and late results cannot replace current counts.
Forms send selected inputs explicitly. Catalog library uses worker `catalog` for shared SQLite publication, with
independent JSON and native FLAC export toggles and per-run optional extraction-group overrides. The form explains that
extracted records go to the required database and optionally to Catalog JSON; original FLAC archives are separate.
The scan guide opens on demand beside Scan depth and describes each profile's default work and use, the effective
optional groups and rescan policy. Library recheck and Settings actions share a compact toolbar above the list.
Its pre-run timing reference is the elapsed time of the last successful, non-replacement catalog batch in this
session with the same sources, folder exclusions, profile, overrides, rescan, outputs and connection/configuration
revision. Failed, paused and replacement runs do not supply a reference. It is unavailable without a matching run,
is not persisted, and does not predict changes in files, cache reuse or machine load. In-run progress remains
work-driven and independent of this reference.
The worker advertises `catalog.group-overrides.v1`; the protocol documents mandatory group coverage, profile defaults and
signal's integrity dependency. The worker client refuses non-empty overrides when the connected worker does not
advertise that feature. Find duplicates uses worker `listCatalogs` to list shared SQLite
collections by stable library ID. Unready entries are visible but disabled; there is no JSON-directory fallback.
All collections start unchecked when the app first opens Find;
configuration activity does not select duplicate inputs. Choices are private to the current Desktop connection
and survive navigation and inventory rechecks; newly discovered collections remain unchecked.
Each selected source or saved catalog can also retain a folder scope in the Desktop user-data store, keyed by
operation and collection identity with its source root as a guard. The picker loads one level on demand through
`listSourceFolders`; it excludes subtrees without changing roots or membership. Batches carry exclusions by source
entry, not by path. Its viewport-bounded folder panel uses a horizontally scrollable, single-line tree for long names;
Escape and the close control return focus to the trigger. Shared browse, refresh and related actions retain visible
labels alongside decorative icons.
Find shows the folder-scope trigger beside every ready collection, disabled until that collection is checked,
so the optional selection is discoverable before searching. Its collection guidance explains that unchecked
subfolders are excluded from this search, not removed from the catalog.
Duplicate freshness includes the submitted scope. Scoped searches cannot run whole-album
review copies, but their report albums remain manually selectable. Copy buttons show the folder-scope restriction;
including all folders requires a new search before copying becomes available.
The collection availability filter defaults to **Ready only**. Three visible buttons (**Ready only**, **Not ready**,
**All collections**) show their counts and apply immediately; the pressed state identifies the active filter.
Filtering changes visibility only, retaining checked collections and displayed results without launching work.
The list reports how many collections are shown and shows each collection's source. Unready collections remain
disabled when revealed; an empty ready view directs users to **Not ready** for the reason.
**Refresh collections** re-runs only the inventory; it never rescans audio and does not affect displayed results.
Collection checkboxes edit the next search's inputs only. The bottom action bar owns the only search action:
**Not searched yet** offers **Find duplicates (N collections)**, **Up to date** offers **Search again** (primary when the
displayed report is unavailable), out-of-date or unverifiable results offer **Update results (N collections)**, and the
checking/searching states offer none. That action explicitly starts one search
for the selection captured at submission; checkbox edits never launch or cancel matching or report preparation.
Ready checkboxes remain usable during an active search and report preparation. Deselecting the last collection
keeps the previous report visible and disables Find until at least one ready collection is selected.
The prior validated report remains visible during replacement. Review-copy actions are disabled when its selected-set/content key
does not match the current selection, including an empty selection. A visible freshness banner distinguishes current,
out-of-date and checking results. Search freshness compares the submitted collection paths/content keys,
configuration revision and backend/output context to current inventory; stale reasons are named, result groups collapse
and dim, and the action becomes **Update results (N collections)**. Collection rows mark which catalogs contributed
to the displayed search. Selection identity includes sorted catalog paths, validated manifest content keys and the
loaded configuration revision; draft edits do not change the submitted identity.
Once replacement report preparation begins, the displayed prior report remains visible but its folder, selection and
copy actions are unavailable until a new Find successfully loads its report: the main-process reader may already
own a different snapshot.
Shared inventory rows are selected by stable library ID rather than the common database path. Selected catalog
roots are checked for identical or parent/child paths and show an inline warning without changing selection or
starting work. Their committed
generation keys invalidate the selection's previous duplicate results after a successful catalog update.
Inventory support is initially unknown, not unsupported. Find shows readiness checking immediately,
outside the picker. Report preparation shows progress only after an explicit search.
When available, request-scoped structured inventory events show the current stage, detail and completed/total units;
these are stage counts, not a whole-operation percentage. Older workers remain indeterminate.
Find, legacy catalog inputs and review copies are blocked while inventory is pending;
an inventory error remains visible outside the picker, blocks Find and offers a recheck even without picker support.
Only a successful unsupported inventory response enables the legacy path form. Refreshes share a pending request
only for the same backend/configuration/output/revision context; a changed context starts its own request and
discards old responses. Rechecking on navigation preserves private catalog selections and the prior report.
An unchanged output root is omitted from ordinary operation requests; a changed
output override is sent, and the separate review-copy request sends its required output root.
Import defaults its catalog input to `<output-root>/catalog-json/<source-folder-name>`, matching worker scan output;
after a multi-source choice this defaults to the first selected source. Find duplicates uses the catalog inventory and
does not infer duplicate inputs from the selected audio source.
Duplicate reports default to a unique JSON file in the output root, refreshed after each attempt
so another run does not overwrite the previous report. Manual catalog/report choices (including cleared fields) are
preserved when defaults refresh. Configuration loading updates audio inputs, never catalog inputs with audio paths.
Computing defaults creates no files or directories; backend path validation remains authoritative.
Catalog suggestions use the selected source independently of the visible operation page; navigating to another
page does not change the duplicate catalog or discard pending results.
Track duplicate reporting and saved-catalog export reuse the ready-catalog inventory and stable library-ID selection.
Track reports are written to a unique, editable JSON path and compare stored hashes without reopening audio. The
Database panel's **Export** tab previews committed records, optional-group
coverage and sample tracks, then exports selected data as CSV or JSON with optional format/finding filters. The
worker client requires `catalog.csv-export.v1` for the base operation and `catalog.export-options.v1` for configurable
requests. Repair can optionally select a ready catalog whose source
path matches the repair input and provide exact finding codes; the worker's `repair.catalog-findings.v1` feature is
required, and catalog findings only narrow the files that receive fresh repair inspection.

Conversion/catalog failure diagnostics capture the original source roots, including each worker in a source batch,
not the page's subsequently edited selection. Supported track diagnostics and saved catalog failures offer a reviewed
Quick repair handoff for individual tracks or albums. It opens Repair, selects only the original source and relative
targets, preserves the original errors, and suggests metadata or integrity/container/decode checks. Unknown errors
default to inspection; error text never proves an edit safe. Nothing executes on handoff. The user can deselect targets
and edit categories; clearing all targets disables actions, and changing targets invalidates preview. Clearing the
targeted scope to inspect a library requires confirmation. Targeted requests require exactly one source and
`repair.paths.v1`; explicit categories require `repair.categories.v1`. This scope cannot combine with catalog findings.
The UI explains unchanged companion copying and retains separate Convert/Catalog source choices.

Conversion/repair first request `preview`, display the textual summary, then require execution confirmation.
Execution sends a fresh request; a preview is not a persisted plan or authorization to bypass backend preflight.
Blank MP3 choices preserve the backend's configured tag policy.

Duplicate reports are accepted only as regular files no larger than 256 MiB
(`duplicate-report.mjs#maxDuplicateReportBytes`) with supported schema/group/pair fields. Parsing, validation and
group serialization run in a short-lived Node worker thread, not Electron's main thread.
Stopping preparation aborts the active reader thread or renderer scoring, invalidates late results, and does not
automatically retry or start another search. The user must run Find again to load new results.
`duplicates:read-report` returns a snapshot ID, status, statistics and group count; `duplicates:read-groups` returns
up to eight compact group JSON strings per request. A newer validated snapshot replaces the previous one; stale IDs
are rejected. This avoids copying the full metadata graph or one large string through IPC and contextBridge.
The renderer decodes groups and scores suggestions in short batches that yield for input and paint. A visible
loading status disables Find and album selection/copy actions until preparation finishes. Changing the backend context
or legacy catalog path invalidates pending preparation; late results cannot restore stale groups or selections.
Reader failures remain visible errors. Draft collection edits preserve submitted results but gate copies against their
identity. Page navigation and editing the next report's output filename do not invalidate duplicate results (UI-K-009).
Validated groups become available before advisory scoring,
so a scoring failure cannot hide the report. Loading results or returning to Find never scrolls or moves focus
automatically. A status notice in the search form announces that results are available below and shows the
duplicate-group count, marking outdated results explicitly. **View results** scrolls to and focuses the results region
only on user activation, keeping its heading below the sticky operation-status strip. Manual scrolling remains available.
Loaded results identify their report path.
Search setup and output are visually separate: results always render in a distinct **Results** panel below the setup,
whose sticky header shows group/collection counts, search time, a freshness chip and **Close results**; without a
report it shows a searching or empty state.
Only a completed Find starts report preparation; there is no saved-report picker, dialog IPC or renderer action for
opening an existing duplicate-results JSON file. The visible report heading identifies the current search's output
filename and creation time when recorded. The background reader is retained for automatic loading of generated results,
bounded group transfers, cancellation and folder authorization. It passes through the report's optional descriptive
`context` (malformed context is dropped, never fatal) for the results summary; it never authorizes review copies.
**Close results** clears the renderer state and calls `duplicates:close-report`, which releases the main-process
snapshot and the album folders it allowed opening. Reports are snapshots, not fresh verification. Desktop does not track
or restore previous searches after restart; old report files and existing user-data pointers are left untouched.
Missing/corrupt reports remain explicit errors; reports are neither deleted nor silently regenerated.
A fresh default report path remains unique.
**Find** is report-only: its request carries no `duplicateQuarantinePaths`, so earlier checkbox selections are never
re-sent, and the report stays visible afterwards, also after a review copy (UI-K-010). The main process remembers the
albums of the latest validated report; **Open folder**/**Open all folders** (`duplicates:open-album-folder`) open only
those existing directories through the shell, so the renderer cannot open arbitrary paths. Authorization and stat
use the original report path; Windows namespace prefixes (`\\?\` and `\\?\UNC\`) are removed only for the shell
launch. Shell failures name the path and include the OS reason and a file-manager/refresh workaround.
Users can select any reported album for review and confirm the copy (`copySelectedAlbumsForReview`, UI-K-010), which
names its destination `<output-root>/quarantine`. Only then are the selected paths sent as a separate `duplicates`
request with `duplicateSelectionAction: "copy"` (`duplicateCopyParameters`). Duplicate review has no source-moving
or source-deleting action; the originals and catalog data remain unchanged. A failed copy reports that some review
copies may already exist, without implying any source album changed.
Find captures its saved selection profile when the search starts. Once the validated report is loaded,
`duplicateAutoSelect.mjs#autoSelectDuplicateAlbums` pre-checks eligible albums without an Apply step.
If the profile cannot be loaded, the report remains available for manual review.
Profiles are stored in the separate, version-1 `duplicate-selection-profiles.json` file in Electron user data, not in
`ui-settings.json` or backend configuration. The user can set format preference (lossless, MP3 or neutral), confidence
floor, score margin, external-cover preference and protected roots, then choose a profile for the current report.
The scorer uses only report evidence already retained by the Desktop reader. It requires direct high-confidence
pairings with complete track coverage, matching album/artist identity and same-edition evidence; weak matches,
different dates/release IDs/edition markers, user-data tags, incomplete/changed tracks, linked entries, material
matched-track duration differences, differing channel/resolution profiles and uncertain audio evidence remain for
manual review. Candidate-only companion files also block automatic pre-selection. Audio preference ranks before the
report-derived metadata score; metadata cannot reverse the chosen quality tier, and the configured margin must still
be met. Reported clipping and sample-count findings affect quality evidence. Unknown data contributes no score. The
result names the profile and explains each decision;
manual checkbox edits are tracked separately and a profile re-application requires confirmation when those edits
would be replaced. Clearing suggestions leaves manual selections intact. Auto-selection is not copy authorization:
the separate explicit copy confirmation, output destination and backend revalidation remain authoritative (UI-K-010).
The UI does not authorize unspecified paths. Toolkit CLI/menu behavior remains without automatic ranking.
`App` keeps one asynchronous `createDuplicateAutoSelector(report)` per loaded report. It caches profile-independent
facts by report object identity, so switching profiles only re-ranks; a report must not be mutated while its selector
is in use. Cancellation discards partial results. The synchronous `autoSelectDuplicateAlbums` entry point uses fresh
caches for each call and shares the same scoring rules.
Each group has a copy button restricted to its selected albums; the global copy button still sends all selected albums.
Both share the same confirmation and worker request flow. Completing a group copy clears only its submitted selections,
preserving selections in other groups. Copy completion is reported without removing albums from the review list or source.
The catalog and report paths stay above a separate, collapsible review section. The profile
controls identify which profile produced the current suggestions; the group filter affects visibility, not selection
or the scope of the global copy. Filtered-out groups stay mounted with `hidden`, so changing the filter does not
remount the list and keeps groups expanded. Groups start collapsed. Expanding one mounts its editions and group-scoped
actions. Collapsed headings compute only their title, not a full album inventory, and `content-visibility` defers
offscreen collapsed-row layout/paint while retaining native disclosure, keyboard access and selection state.
`test:duplicate-scale` covers 25-500 generated groups, load-time blocking, interactions and full-list scrolling with
collapsed groups and expanded comparisons. This tested range does not require JavaScript list virtualization;
group count alone is not a bound on report complexity or performance on every machine.
Match evidence, side-by-side file comparison and each track's detail table expand independently.
Selections remain in `App` so collapsing any level cannot change removal choices. Only direct reported pairs can
be selected for side-by-side comparison; rows follow `trackPairs`, with unpaired tracks shown explicitly instead of
guessing by filename or order. The detailed folder list displays file sizes, durations, codec and modification time;
recursive reports also include nested CD/bonus tracks aligned by relative path, explicitly not matcher evidence.
Artwork/companion entries use full album-relative paths; only current SHA-256 equality claims equal file content.
The expandable match-evidence section groups tag/audio differences by track with a column per album, and lists
unpaired tracks and differing or album-only companions. Missing, different and unknown values are distinguished;
nested tracks are only aligned by relative path and are not represented as matcher evidence. Links are listed but never followed. Old
immediate-only reports show a rerun notice rather than implying full coverage.
The report reader validates optional `albumDetails` and retains pairings; old reports show a clear update/rerun notice.
Current scoped tags retain spelling, empty values and full text. Track tables default to differences and unknowns,
with a switch to all fields. Unknowns never count as equal. Artwork MIME/dimensions/type/bytes, native tag
frames/encodings, stored hashes, integrity and findings are explicitly scan-time evidence, not image content or
fresh verification. Changed/missing/added tracks advise rescanning. Report data is rendered as text, not HTML or
file URLs; no new renderer filesystem or arbitrary-path access is added.

Worker startup/version/parse failures and termination without completion must not look successful. Cancellation
terminates the worker; already installed outputs may remain. Do not imply transactional rollback.

Pause and unfinished work follow the public protocol's pause section (toolkit F-014). **Settings > Library work**
saves `pauseScope` (`album`, the legacy/default value, or `item`) in desktop `ui-settings.json`, independently of
backend configuration. A single **Pause** action is offered only for executed convert, repair, scan, resume and retry
runs with the advertised feature. Main captures the saved policy when a run starts; `operation:pause` accepts only
its request id, not a renderer-selected scope. Main writes the control line through
`WorkerRunControl`, or keeps it pending until the worker's `started` event. A `paused` completion is a distinct run state,
not a failure or cancellation. False IPC results are reported rather than shown as accepted. Startup/progress events
cannot overwrite a pending pause message; completion or failure clears the pending state. Restoring the policy
defaults changes only its draft until Save. Saving Library work writes only `pauseScope`; it does not reload backend
configuration or reset backend-editor drafts or session-only FLAC overrides.
For sequential multi-source runs, a pause request that arrives between a source completion and the next source start
is retained and stops the batch at that boundary. The UI explains that unstarted sources need a new run because they
are not part of the completed worker job.
The **Unfinished work** panel lists `listUnfinishedWork` results (status, reason, item
counts, suspects) and offers Resume (also skipping suspect files), Retry failed items, or Dismiss; Resume is hidden
for running or stale jobs, and Retry is offered only for failed-items jobs. Older workers without the feature yield an
empty list. Desktop requests stale records too, shows their output location and recovery guidance, and offers
**Refresh unfinished work** without starting a run. Jobs also refresh on connection changes, at startup and after
operations. The panel appears immediately while checking, even before any jobs have been returned.
Job cards and resume-setting prompts appear only on the page that owns the job's operation (scan jobs belong to
Catalog library); other pages show one compact status notice per owning task with a **View** button. Startup
checking, listing failures and the dismissal notice stay global because they concern shared recovery state.
Pending checks and dismissals are non-interactive status lines (`role="status"`), not disabled buttons. Generally,
a button the user clicked keeps its busy label with `aria-busy` and a spinner, while automatic background work keeps
button labels stable and reports progress in adjacent status text; disabled quiet/browse buttons are visibly dimmed.
New workflow runs wait for checking or dismissal to finish; each pending action has visible status.
Refresh only reloads job status, while Resume starts restoring the original saved work with an immediate
loading message before backend progress arrives. Dismiss warns before forgetting a job that a retained output marker can block reuse and preserves
the backend's guidance afterward; it does not modify the output. Main holds an Electron `powerSaveBlocker`
while any operation runs. The backend owns job state; the desktop stores no job state.
The panel is hidden while an operation is active, including immediately after Resume or Retry. Completion or
launch failure reveals it again if unfinished work remains. Scan entries explain that resume reloads saved
results and repeats folder/track inventory before fetching unfinished or changed records.
Before a window closes or the app quits during work, Desktop requests the saved pause policy when advertised and waits
up to 20 seconds; if pausing is unsupported or the worker has not completed, it stops the worker and waits up to five
more seconds. If ownership cannot be made safe within those bounds, the window stays open and reports the problem.
A macOS window can be reopened; operation events target the current main renderer rather than a destroyed one.
If Resume is rejected because output-shaping configuration changed, the unfinished-work panel offers a separate
**Resume with current settings…** action. It requires confirmation before sending `acceptChanges`; the ordinary
Resume path never accepts changed settings implicitly.
Resume replays the job's saved request; page settings do not apply, except the error policy. When the page's convert
or catalog error policy differs from the job's saved one, Resume first shows an alert with both policies and offers
**Resume with this page's policy** (sends a session-only `continueOnError`/`maxErrors`, worker feature
`jobs.resume-error-policy.v1`), **Revert to job's policy and resume** (sets the page back to the saved policy and
sends no override) or Cancel. The chosen policy is kept for an `acceptChanges` or mass-removal retry of that resume.
A convert job started without an explicit policy followed the configured default, so it is shown as such and the
page is not changed when resuming with it.
Failed operations show an `OperationFailure` panel with validated backend diagnostics, full affected paths and known
resolution steps instead of only a generic status. Older workers fall back to retained stderr/stdout; no log wording
is parsed into an error code or recovery authorization. Startup/protocol failures keep their real message and raw
diagnostics. Logs remain available on demand.
For conversion diagnostics explicitly offering `chooseOutput`, the user can select another output root. This only
updates the form and invalidates the preview; the user must request a fresh preview and separately confirm execution.
The app does not delete/move partial output or remove markers. Source-state blockers never offer this output recovery.
A catalog run refused with diagnostic `catalog-mass-removal-required` offers **Confirm catalog update**. After an
explicit confirmation naming the counts, the app reruns only the refused source, with its folder exclusions and
`allowMassRemoval: true`; later sources in the batch are not started. The authorization is never saved or sent by
default, and a second refusal does not chain another retry. The backend removes the refused run's failed job once
the authorized run completes, so Unfinished work does not keep offering it. Resuming that job from Unfinished work
is refused the same way and offers the same confirmation, which resumes the same job with one-off
`allowMassRemoval: true`. A pending confirmation is discarded when the backend, configuration file or revision,
output folder or database contents change, and when another operation starts.

Run status, progress and the stop action live in a compact status strip independent of raw worker output.
No log panel is docked in the workspace. `RunProgress` and `progressPresentation` provide the same fixed 76px strip and
two reserved 20px text rows for all five operations, conversion/repair previews and separate quarantine requests.
Row one shows the operation, **Estimated** overall percentage, measured phase counts and elapsed/optional phase ETA.
Row two shows stage/track context and an ellipsized filename, without a separate per-file bar or percentage.
Exception: during repair phases or conversion execution, a file displayed for at least 5 s with a fresh measured
fraction (strict-decode bytes or encoding time) gets a small inline bar and percentage on row two.
Full detail/path is available on hover, through keyboard-focusable accessible text and in logs. Narrow layouts hide
secondary timing/operation text; stage and filename can ellipsize without wrapping or changing the strip height.
The overall bar's outer width is fixed by the strip, not its percentage.

The Node client validates optional structured snapshots negotiated through `progress.structured.v1`; the renderer
never parses informational messages for counts/percentages. It rejects stale request events and older sequences,
resets all progress at request start and updates local elapsed time without simulating work. While awaiting the first
snapshot or loading the catalog scan cache without a measured count, the strip avoids a placeholder 0%; cache
preparation shows activity text and keeps any already measured batch progress. Legacy backends show
an indeterminate bar and an explicit structured-progress-unavailable label. Only authoritative successful completion
shows 100%; failures/cancellation retain partial estimates and hide stale item details. Worker phase ETA is explicitly
current-stage, not whole-run. Parallel items are representative activity, not an exact active-worker count.
**View logs** and **Stop** remain beside the strip. **View logs** opens a same-window overlay (Escape or the backdrop closes it)
with copy, follow-latest and **Open in new window**. The main process keeps a bounded log buffer for the current
operation (the latest 200,000 characters) and streams it to both views. The single auxiliary window closes with the
main window. Logs never open automatically; previews and failures direct users to them through the status message.

## Independent build and delivery

The module has its own npm workspace, lockfile, tests and packaging. Builds require no CMake/compiler/backend source.
The desktop installer contains renderer, Electron main/preload and the Node client, not the toolkit or FFmpeg.
Packaged main loads the client from `process.resourcesPath`; development loads the module-local built client.
Runtime setup requires a compatible separately installed backend and its native prerequisites.

Guides: `docs/guides/`. Features: `docs/features/`. Durable reasons: `docs/knowledge/`; use explicit module-root
knowledge commands from `AGENTS.md`. Do not duplicate toolkit implementation knowledge here.
