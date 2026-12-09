# F-006: Shared SQLite catalog

Status: active

## Behaviour
The shared SQLite database defaults to `catalog.sqlite` in the versioned per-user configuration directory;
`Catalog.DatabasePath` can select another supported local-storage path. `Catalog.StorageKind=network` refuses the
live database, and automatic classification fails closed for network or unclassified storage.

The database uses schema v3 for full runs and upgrades to v4 on the first scoped publication. Stable configured library GUIDs are unchanged. `catalog` extracts each selected library
directly and `CatalogDatabase::Import` publishes the in-memory records in a `BEGIN IMMEDIATE` transaction,
upserts current album/file records, soft-removes records
positively verified absent from disk, and increments the library generation. Records omitted from the scan whose
paths still exist are retained but excluded from current matching. A failed publication rolls back all row
changes. A missing or empty `mediaName` uses the source folder name for publication and display. SQLite uses WAL
with `synchronous=FULL`; the application updates the live database rather than replacing
the database file or manually deleting journal sidecars (K-111). The destination must be outside the recorded source
library. Reconciliation requires a completed catalog run and a reachable, listable source root. An explicit
worker folder exclusion stops discovery and reconciliation under that subtree. Excluded rows stay unchanged even
if the files are gone. The latest full scan remains visible, and partial JSON exports never replace a full export.
Removals exceeding 20% of currently present files or exceeding 500 files require explicit authorization. The menu
requests `REMOVE` after `RUN`; CLI `catalog` uses `--allow-mass-removal`, and worker `catalog` uses
`allowMassRemoval: true`. Resuming a refused catalog job takes the same one-off authorization (`resume
--allow-mass-removal`, worker `resume` with `allowMassRemoval: true`); it is not saved with the job.
The publication transaction recomputes the removal count and rolls back when mass removal
is not authorized; a refused worker run reports diagnostic code `catalog-mass-removal-required`.
Menu and `catalog` runs reject publication if another operation changed the library generation during the
current extraction attempt. Different library IDs cannot register overlapping roots by default.

Worker clients advertising `catalog.replace.v1` may explicitly replace overlapping saved collections by supplying
`replaceCatalogs` as the exact set of `{libraryId, generation}` values returned by `listCatalogs`, plus a new
`backupPath`. Configured-only inventory rows expose their configured ID, generation `0`, and backend-resolved
conflicts; saved inventory rows provide the generation for each conflicting saved ID. The backend checks that the
approved set matches every overlapping saved root, including forgotten or disabled collections, both before scanning
and inside the SQLite transaction. A mismatch or stale generation fails without mutation. Replacement honors folder
exclusions and rereads every included file; it never reuses records by another library ID. Scoped replacement requires
`catalog.replace-scoped.v1`. The
validated backup is created before publication, and deletion of all replaced collections plus insertion of the new
collection are one transaction. Parent roots may replace multiple saved children; selecting a nested root deletes the
entire saved parent catalog, including records in excluded folders. Settings entries and enabled flags are unchanged,
and source files remain read-only.
Replacement is refused while another unfinished catalog job reserves a replaced ID. Optional JSON/archive export
failure after SQLite commit remains committed under the existing export contract.

Rescan modes: a **quick** rescan (default; incremental cataloging enabled) reuses a committed record when the file's
relative path, size and UTC modification time are unchanged and the record covers the requested profile, extraction
groups and signal settings; new, changed and insufficiently covered files are read. A **deep** rescan (`--deep` /
`--full-rescan`, worker `fullRescan: true`, menu `DEEP`) reads every file. Both soft-remove missing files under the
rules above. After each committed publication the run logs and, for workers advertising `catalog.rescan-summary.v1`,
reports per library the mode and the reused, read and removed-file counts (`completed.catalogSummaries`). Tracks
restored from a resumed job's checkpoint count as reused. With `Incremental=false` a quick rescan reads every file.

The Desktop **Database** panel's Collections tab lists committed and forgotten database entries
independently of the current Settings list, including their source root, saved row counts, generation, last complete
scan and overlaps with configured or saved roots. Removing a source from Settings only removes its default selection;
it does not alter source files or catalog rows. **Forget** excludes a collection from matching but retains its saved
records and root reservation. **Delete saved data** requires a new SQLite backup destination and removes the selected
library transactionally only after the backup validates. It never deletes source files or external JSON/archive
exports. Both actions are generation-bound; a stale selection or a catalog job with an unfinished registered
reservation is rejected. Overlap failures
identify both the selected and retained collection, whether the selected folder contains or is inside the saved one,
and the resolved selected root when it differs from the configured path (for example a mapped drive letter resolved
to its network share). They explain that disabled/removed Settings entries do not release the saved root.

Worker database maintenance (`database.maintenance.v1`) reports database facts, integrity, content statistics and
saved files missing from disk; creates validated backups; optimizes the file; repoints a moved collection to its new
root without losing history; prunes removed-row history after a preview and a validated backup; and restores a
validated backup after first backing up the live database. Relocation and pruning are generation-bound; mutating
operations are refused while a catalog job holds a reservation. See `docs/api/worker-protocol-v1.md`.

Menu option 2 ("Catalog library") previews all selected libraries and uses the same SQLite-first operation as CLI/worker
`catalog`, with optional JSON and FLAC archive exports. Menu option 3 reads committed rows by
stable library ID. The catalog menu offers Standard (metadata), Verify (plus full decode and integrity hashes), and
Analyze (plus signal measurements). Preview estimates cache reuse and metadata rereads using the same inventory,
extraction-group coverage, scan-tier, size/mtime, and analysis-settings checks as import; Verify and Analyze also
estimate decode candidates and compressed source bytes. Estimates are preliminary and may differ if files change or
become unreadable. With incremental scanning enabled, menu option 2 uses only committed SQLite records from
the same library root and extraction settings; it checks each file's size, full-precision mtime and requested tier
and selected extraction-group coverage before reuse. G1 identity, G2 technical properties, G3 normalized tags and G5
structure are mandatory; G4 raw tags and G6 findings are optional, Verify adds optional G7 integrity, and Analyze
adds G8 signal measurements (which requires G7). CLI, worker, menu and Desktop expose per-run optional-group
overrides. Cataloging publishes from the same extraction pass; optional JSON exports are not an import source.
Split albums are validated before publication; incomplete or inconsistent records fail before database writes.
Live progress separates extraction from transactional record processing.

CLI `catalog-export --library-id <id> [...]` and worker `exportCatalogCsv` export selected committed snapshots without
reopening source audio. They support CSV tables or a single JSON catalog, selected data groups, exact audio-format
and finding-code filters, and a read-only preview with matching counts, sample tracks and extraction-group coverage.
CSV always writes `tracks.csv`, with optional `tags.csv`, `structure.csv`, `findings.csv` and `verification.csv` tables
according to the selected groups, plus a provenance `manifest.json`; JSON writes `catalog.json` with library/run
provenance and the selected record projection. Identity and library-relative paths are always included. The export
refuses overwrite, stages files before installation, and rejects destinations overlapping source roots or the live
database. Preview reads the same committed snapshots but creates no output directories or files. Missing scalar CSV
values use `\N`; empty strings remain empty. Spreadsheet-like formula prefixes in text are apostrophe-prefixed and
documented in the manifest. Unavailable optional groups are reported in preview coverage rather than rescanned.

## Entry points
- Menu option 2 → `app/AudioLibraryToolkitMain.cpp#CatalogConfiguredLibraries`
- Menu option 3 → `catalog/CatalogDatabase.cpp#CatalogDatabase::ListLibraries`, `catalog/CatalogDatabase.cpp#CatalogDatabase::ReadAlbums`
- `AudioLibraryToolkit catalog <library-id-or-path...> [--profile standard|verify|analyze] [--allow-mass-removal]` → `app/AudioLibraryToolkitMain.cpp#ApplicationServiceOperations::Catalog`
- Worker `catalog` with optional `allowMassRemoval` → `app/WorkerProtocol.cpp#makeOptions`
- Worker `listCatalogs`, `forgetCatalog` and `deleteCatalog` → `app/WorkerProtocol.cpp#makeOptions`
- CLI `catalog-export --library-id <id> [...]` and worker `exportCatalogCsv` → `app/AudioLibraryToolkitMain.cpp#ApplicationServiceOperations::ExportCatalogCsv`
- `catalog/CatalogDatabase.cpp#CatalogDatabase::Import`
- Saved collection maintenance → `app/AudioLibraryToolkitMain.cpp#ApplicationServiceOperations::ForgetCatalog`,
  `app/AudioLibraryToolkitMain.cpp#ApplicationServiceOperations::DeleteCatalog`,
  `catalog/CatalogDatabase.cpp#CatalogDatabase::ForgetLibrary`,
  `catalog/CatalogDatabase.cpp#CatalogDatabase::DeleteLibrary`
- Worker database maintenance → `app/AudioLibraryToolkitMain.cpp#ApplicationServiceOperations::Database`,
  `catalog/CatalogDatabase.cpp#CatalogDatabase::ReadDatabaseInfo`, `catalog/CatalogDatabase.cpp#CatalogDatabase::Validate`,
  `catalog/CatalogDatabase.cpp#CatalogDatabase::Optimize`, `catalog/CatalogDatabase.cpp#CatalogDatabase::RelinkLibrary`,
  `catalog/CatalogDatabase.cpp#CatalogDatabase::PruneLibrary`, `catalog/CatalogDatabase.cpp#CatalogDatabase::RestoreFromBackup`

## Design and knowledge
- DESIGN: `AudioLibraryToolkit/DESIGN.md` → Shared SQLite catalog; Output-directory anchoring; Files and schemas
  (SQLite catalog schema v3)
- K-042 SQLite long-path VFS; K-115 stable library-relative file identity; K-130 scoped reconciliation;
  K-050 complete album fragments;
  K-111 transactional publication and SQLite-managed sidecars;
  K-120 operation exports and shared catalog storage; K-121 mass-removal authorization;
  K-123 mandatory evidence and optional group coverage

## Acceptance checks
- [ ] Configured libraries have stable GUID identity; files use `(library_id, relative_path)` and repeated cataloging does not duplicate rows.
- [ ] A changed configured root cannot publish until explicitly relinked; mismatched file evidence, unapproved
  overlaps with saved collections, and stale selections leave current rows and root history unchanged.
- [ ] An older extraction or removal preview cannot overwrite a newer generation, even with removal authorization.
- [ ] Menu cataloging publishes captured records into the shared schema-v3 database with no JSON unless selected.
- [ ] Catalog preview distinguishes estimated cache reuse and metadata rereads; Verify/Analyze estimate decode
      candidates and compressed input bytes with an uncertainty note, while full rescan estimates no cache reuse.
- [ ] Duplicate menu reads the committed catalog by stable library ID and works without JSON exports.
- [ ] Collection inventory returns full-run IDs and counts from existing v3 catalogs whose `library_status` view
      omits the run-ID column, without modifying the database.
- [x] Desktop inventory includes saved records that are disabled, removed from Settings or forgotten, with their
      root conflicts and generation; removing a Settings entry warns that its saved catalog remains.
- [x] Forgetting a collection excludes it from duplicate matching but keeps its database records and root reservation.
- [x] Permanent removal rejects stale generations and unsafe/overlapping backup paths; it requires a validated
      backup, deletes only the selected database library and releases its root reservation without touching source
      files or external exports.
- [x] Catalog preflight explains the names and roots of both collections when a selected root overlaps a retained
      saved catalog, including when that catalog is disabled or absent from Settings.
- [x] Database maintenance prunes only removed history after a backup, relocates a moved root without losing rows,
      and restores a validated backup after a safety backup; source files remain unchanged.
- [x] Relocation to a root overlapping another registered or configured collection is rejected without changes.
- [ ] A complete run soft-removes files and albums absent from the successful catalog run.
- [ ] Removals below or exactly at both thresholds publish without extra authorization; over-threshold publication is refused without it and leaves rows/run history unchanged.
- [ ] CLI/worker mass removal fails closed without explicit authorization; an unreachable source cannot reconcile, even with authorization.
- [ ] Menu mass removal requires exact `REMOVE` after `RUN`; canceling leaves shared catalog rows unchanged.
- [ ] A failed publication rolls back all album and child-row changes.
- [ ] Every table/view and column has a `schema_docs` entry and AI guide metadata exists.
- [ ] A scoped run upgrades v3 transactionally, preserves excluded records and the previous full export, and
      reconciles only included paths under the usual removal threshold.
- [ ] Every finding code has an `enum_docs` entry, and each table/view DDL carries an inline interpretation comment.
- [ ] Non-ASCII and >260-character database paths open on Windows.
- [ ] An incompatible catalog database is refused without modification.
- [ ] Available embedded picture payload hashes round-trip through JSON into the SQLite `pictures` table.
- [ ] Publishing into a database inside the recorded source library is rejected before creating the database.
- [ ] Worker overlap replacement requires the exact current saved conflict IDs and generations, creates a validated backup before publication, deletes all conflicting saved collections and publishes the new collection atomically.
- [ ] Parent replacement removes multiple saved children; nested replacement removes the complete saved parent; stale/missing/extra approvals and publication failure leave all old rows unchanged.
- [ ] Replacement honors folder exclusions, rereads included files, removes all approved old collections including excluded data, blocks unfinished jobs for replaced IDs, and leaves source hashes and configuration entries unchanged.
- [ ] `listCatalogs` includes configured-only entries with their configured `libraryId`, generation `0`, and backend-resolved configured/saved overlap conflicts.
- [ ] Catalog, conversion and duplicate workflows reject simultaneously selected overlapping roots with a clear error before starting work.
- [ ] Re-cataloging in analysis profile updates the profile and both available SHA-256 projections.
- [ ] An incomplete album record set is rejected without changing the existing database.
- [ ] Catalog publication and mass-removal authorization are independent of whether JSON/archive exports are selected.
- [ ] CSV and JSON exports read committed catalog records only, preserve selected data groups and library/run provenance, and never read source audio.
- [ ] Export filters match exact cataloged audio formats and any selected exact finding code; preview reports match counts, sample records and optional-group availability without writes.
- [ ] CSV export preserves repeated tag values, refuses overwrite and rejects destinations overlapping source libraries or the live database.

## Known limitations
- JSON directory import and JSON-directory duplicate matching are not supported; SQLite is the sole duplicate source.
- Overlapping saved roots remain rejected by default. A worker client may explicitly confirm whole-collection
  replacement with the exact current generations and a validated backup; forgetting or removing a collection from
  Settings alone does not release its root reservation.
