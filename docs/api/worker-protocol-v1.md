# AudioLibraryToolkit worker protocol v1

The worker is a headless process interface for external applications and automation. Start the executable with
`AudioLibraryToolkit --worker`, then exchange UTF-8 JSON Lines on stdin/stdout. Standard output contains
protocol events only; diagnostics and session logging go to stderr and the normal application log directory.
The worker executes requests sequentially and remains available until stdin closes.

## Request

Each request has `protocolVersion: 1`, a non-empty `requestId`, `type: "run"` or `"preview"`, an `operation`, and an
object of operation-specific `parameters`. Preview requests are supported for conversion and repair; they prepare and
report a plan without writing outputs. Catalog-export preview reads selected committed records and returns matching
counts, sample tracks and extraction-group coverage without creating output paths. Execution always prepares the
operation again to catch changes since preview.
Paths are UTF-8 strings. The worker validates the request into typed
`CommandLineOptions` and invokes the shared application-service dispatcher used by CLI commands. Configuration
checks, collision handling, and output safety rules remain authoritative.

| Operation | Required parameters | Optional parameters |
|---|---|---|
| `convert` | `inputPath` | `target` (`flac`, `mp3`, `opus` or `aac`), `mp3Quality` (0-9, MP3 only), `bitrate` (kbit/s, Opus 6-510 or AAC 32-512), `downmixToStereo`, `overwrite`, `update`, `unverifiedOutputPolicy` (`rebuild` or `keep`, update only), `jobs` (0-16), `continueOnError`, `maxErrors` (0-100000, 0 = no limit; feature `operation.error-policy.v1`, requires `continueOnError: true`), `playlists`, `noMetadataSidecar`, `metadataSidecar` (`none`, `binary`, `json` or `both`; run-only, overrides `MetadataSidecars` except that `none` is rejected under `required`; not combinable with `noMetadataSidecar: true`), `tagIssueResolutions`, `outputDirectory`, `configPath` |
| `catalog` | `inputPath` (configured library ID or directory) | `fullRescan`, `profile` (`standard`, `verify`, `analyze`), `groupOverrides` (optional extraction-group booleans), `exportJson`, `archiveFlacMetadata`, `continueOnError` and `maxErrors` (feature `operation.error-policy.v1`), `allowMassRemoval`, `replaceCatalogs` (feature `catalog.replace.v1`), `backupPath` (required with `replaceCatalogs`), `outputDirectory`, `configPath` |
| `duplicates` | `libraryIds` (non-empty array of committed library IDs) | `openFolders`, `reportPath`, `duplicateQuarantinePaths` (string array), `outputDirectory`, `configPath` |
| `trackDuplicates` | `libraryIds` (non-empty array of committed library IDs), `reportPath` | `configPath` |
| `listCatalogs` | none | `outputDirectory`, `configPath` |
| `listSourceFolders` | `inputPath` or `libraryId` | `parent` (defaults to root), `configPath` |
| `forgetCatalog` | `libraryId`, `generation` (decimal string from inventory) | `outputDirectory`, `configPath` |
| `deleteCatalog` | `libraryId`, `generation` (decimal string from inventory), `backupPath` | `outputDirectory`, `configPath` |
| `databaseInfo`, `checkDatabase`, `optimizeDatabase` | none | `configPath` |
| `catalogStatistics`, `missingFiles`, `catalogFailures` | none | `libraryIds` (string array; default all saved collections), `configPath` |
| `backupDatabase` | `backupPath` | `configPath` |
| `relocateCatalog` | `libraryId`, `generation`, `newRoot` | `configPath` |
| `pruneCatalog` | `libraryId`, `generation`; `backupPath` for `run` | `configPath` |
| `restoreDatabase` | `restorePath`, `backupPath` (safety backup of the live database) | `configPath` |
| `exportCatalogCsv` | `libraryIds` (non-empty array of committed library IDs) | `format` (`csv` or `json`), `fields` (array containing `technical`, `normalizedTags`, `rawTags`, `structure`, `findings`, `verification`), `audioFormat` (`all` or an exact format), `findingCodes` (array of exact codes, OR-matched), `outputDirectory`, `configPath` |
| `repair` | `inputPath` | `repairPaths`, `repairCategories`, `recoverFlac`, `overwrite`, `dryRun`, `removeId3v1`, `jobs` (1-16), `rules` (string array), `outputDirectory`, `configPath` |
| `initializeConfig` | `libraryPath`, `outputDirectory` | `configPath` |
| `initializeDefaultConfig` | none | `configPath` |
| `readConfiguration` | none | `configPath` |
| `checkConfigurationUpgrade` | none | `configPath` |
| `migrateConfiguration` | `configRevision` from the check | `configPath` |
| `validateConfiguration` | `configRevision`, `configurationPatch` (JSON object encoded as a string) | `configPath` |
| `saveConfiguration` | `configRevision`, `configurationPatch` (JSON object encoded as a string) | `configPath` |
| `listUnfinishedWork` | none | `includeStale`, `configPath` |
| `resume` | `jobId` | `skipSuspect`, `acceptChanges`, `allowMassRemoval` (catalog jobs; feature `jobs.resume-mass-removal.v1`), `continueOnError` and `maxErrors` (convert and catalog jobs; feature `jobs.resume-error-policy.v1`), `configPath` |
| `dismissUnfinishedWork` | `jobId` | `configPath` |
| `retryFailedItems` | `jobId` | `configPath` |

The last four operations are advertised by feature `jobs.resume.v1`; see [Pause and unfinished work](#pause-and-unfinished-work).

Example:

```json
{"protocolVersion":1,"requestId":"c7f7","type":"run","operation":"catalog","parameters":{"inputPath":"D:\\Music","outputDirectory":"E:\\AudioOutput","profile":"standard"}}
```

`catalog` extracts audio records and publishes them to the shared SQLite database. Its default `profile` is `standard`;
`verify` adds integrity decoding and `analyze` adds signal measurements. `exportJson`, `fullRescan`, and
`allowMassRemoval` are booleans defaulting to `false`. `archiveFlacMetadata` is `none` (default), `binary`, `json` or
`both`; the boolean form remains accepted (`true` means `binary`). An optional export failure yields
`completed.status: failed` with an error diagnostic; a successfully
committed SQLite snapshot remains available. The run report distinguishes this with `sqliteCommitted: true`
and records the two optional sink outcomes in `catalogJsonOutcome` and `catalogArchiveOutcome`.
`fullRescan: false` is a quick rescan: a file reuses its committed record only when its relative path, size and UTC
modification time are unchanged and the record covers the requested profile, groups and signal settings; other files
are read. `fullRescan: true` is a deep rescan that reads every file. Both mark committed files missing from a complete
scan as removed (subject to `allowMassRemoval`). Workers advertising `catalog.rescan-summary.v1` add
`completed.catalogSummaries`, one entry per library whose snapshot this run committed:
`{libraryId, mode: "quick"|"deep", reusedTracks, readTracks, removedFiles}`. On a resumed run, tracks restored from the
job checkpoint count as reused. The field is omitted when no snapshot was committed and may appear on a failed
completion when a later step failed after commit.
`replaceCatalogs` is an explicit, generation-bound approval to replace whole saved collections that overlap the
selected root, not to merge their rows. Each array item is `{ "libraryId": "<saved ID>", "generation": <integer> }`;
`backupPath` is a new local file destination for a validated SQLite snapshot made before publication. Clients must
check both the `catalog` capability and `catalog.replace.v1`. The list must exactly match every saved root that
overlaps the selected root, including forgotten or disabled collections; a stale generation, omitted or additional
conflict or overlapping selected roots fails closed. Generations are checked again inside the publication transaction.
Scoped replacement requires the additional `catalog.replace-scoped.v1` feature; clients must check it before sending
non-empty `excludedFolders` with replacement. All included audio files are reread (no cross-ID cache reuse), and the
previous collections' complete database records, including those in excluded folders, are deleted only in the same
transaction that publishes the new collection. A valid backup is required outside the live database and every
configured or saved source root. The source roots and files are never modified.
If publication fails, deletion and insertion both roll back; a failure of optional JSON/archive export after SQLite
commit remains a committed catalog and is reported under the normal export outcome fields. The replacement approval
set and backup path are part of the resumable job invocation, and the backend refuses replacement while another
unfinished catalog job reserves any replaced ID. Committed replacement replay requires the original validated backup
containing the approved old collection generations. If it is missing, restore that backup to its saved path before
resuming; the worker never recreates it from the post-replacement database.
`groupOverrides` may contain `rawTags`, `findings`, `integrity`, or `signal` boolean members; omitted members use
the selected profile's defaults. G1 identity, G2 technical properties, G3 normalized tags and G5 structure are
always extracted. These optional groups correspond to G4 raw tags, G6 findings, G7 integrity and G8 signal; signal
requires integrity. Each catalog record reports its actual `extractionGroups`, and cached records are reused only
when their coverage includes every group requested by the operation. Native FLAC archive export remains an
independent sink. The worker advertises `catalog.group-overrides.v1` in `ready.features`; clients must check it
before relying on group selection because older v1 workers may ignore new fields.

`source.folder-scope.v1` advertises folder selection. `listSourceFolders` emits one stdout JSON object
`{"sourceFolders":["child", ...]}` containing direct child names only. `inputPath` is an absolute source root;
linked/reparse directories are not browsable. `libraryId` browses current committed paths without source I/O.
`parent` and exclusions are UTF-8 slash-separated, root-relative folder paths, without empty, dot or parent
components. `convert`, `catalog` and `repair` accept `excludedFolders` (one array for the selected source).
`duplicates`, `trackDuplicates` and `exportCatalogCsv` accept `catalogExcludedFolders` (an object mapping selected
library IDs to arrays). Empty exclusions preserve existing behavior. Exclusions apply to whole subtrees and are
saved with resumable invocations. A scoped catalog refresh leaves excluded SQLite rows and previous full exports
unchanged. Whole-album review copy is rejected when the duplicate request has exclusions.

`listCatalogs` inventories the SQLite database, not export folders. The `libraryId` identifies
the collection and `contentKey` changes when its committed generation changes. Multiple rows can share the same
`catalogPath`. Pass one or more ready `libraryId` values as `duplicates.libraryIds` to match the committed records.
Shared-catalog reports carry those IDs on `context.collections`, with the committed run ID, commit time, profile and
generation that were read; optional review copies refuse active reservations for the selected libraries and
revalidate the catalog snapshot and source evidence before copying. Selecting a
committed library without current albums completes successfully with no groups.

`exportCatalogCsv` reads the selected committed SQLite snapshots without reopening source audio. `format` defaults to
`csv`; `fields` defaults to `technical`, `normalizedTags` and `rawTags`, while identity and library-relative paths are
always included. `audioFormat` defaults to `all`; otherwise it matches the cataloged format case-insensitively.
`findingCodes`, when non-empty, selects tracks having any one of the exact codes; it can filter by findings without
including the Findings group in the output. Preview emits JSON on the stdout output event with `matchingTrackCount`,
`scannedTrackCount`, up to ten `sampleTracks`, and `extractionCoverage` counts. It does not create an output directory
or file, and unavailable groups are not rescanned.

Run writes a new `catalog-export` folder under `outputDirectory` (or configured `OutDirectory`) and refuses to
overwrite an existing export file or write beneath/overlap configured or committed source roots or the live database.
CSV always includes `tracks.csv`, with optional `tags.csv`, `structure.csv`, `findings.csv` and `verification.csv`
tables for the selected groups, plus `manifest.json` with the selected libraries' committed run IDs and generations.
JSON writes one `catalog.json` containing provenance and projected track records. CSV uses RFC 4180 quoting and UTF-8.
Missing optional scalar values use `\N`; an empty string remains empty. Text beginning, after whitespace, with `=`,
`+`, `-`, or `@` is prefixed with an apostrophe to reduce spreadsheet formula interpretation. The manifest documents
selected fields and filters. Feature `catalog.csv-export.v1` advertises the base operation; clients using configurable
fields, formats or filters must also check `catalog.export-options.v1` because older protocol-v1 workers may not
recognize those parameters or preview requests.

`trackDuplicates` writes a separate track-level report from stored whole-file SHA-256 and verified decoded-PCM
SHA-256 evidence. It does not traverse source audio, decode on demand, or expose copy/delete actions. Whole-file
matches are labelled `byte-identical`; PCM matches are labelled `decoded-pcm-identical`, so tag/container changes
that preserve decoded audio remain distinguishable. Groups are scoped as within-album or across-albums. Tracks with
neither usable hash are counted as insufficient evidence, not treated as unique or equal. The report records each
selected library's committed run ID and generation. Feature `duplicates.tracks.v1` advertises the operation.

For MP3 conversion, `tagIssueResolutions` is an optional object keyed by `emptyValues`, `numericGenre`,
`embeddedNul`, `flacOnlyBlocks`, and `replayGain`. Values are `apply`, `alternative`, `skipFiles`, or `stop`,
subject to the choices supported by that issue type. Unspecified detected issues remain unresolved: the configured
`TagIssueResolution: "auto"` policy applies recommended choices; otherwise the operation stops before writing.

For conversion, `update` trusts only a completed schema-v2 audit matching the source/output roots, target, conversion
profile and per-file snapshots. It keeps matching outputs, replaces stale ones, and reports orphan outputs without
deleting them. If existing outputs have no trusted manifest or have a different profile, `unverifiedOutputPolicy`
must be `rebuild` or `keep`; `keep` does not make those outputs trusted for future updates. Source snapshots are
checked before installing results. `update` cannot be combined with `overwrite`. `jobs` sets concurrent encodes for this request (0 automatic) and
`continueOnError` records failed files and converts the rest; both default to `ParallelJobs` and `ContinueOnError`.
With `continueOnError: true`, `maxErrors` pauses the job (`pauseReason: "error-limit"`, exit code 3) once that many
files have failed in the current session; resume retries them and the count starts again.
`playlists` writes a `<folder>.m3u8` per output folder and defaults to `Playlists`.
`lossySources` (`skip`|`copy`|`transcode`, lossy targets only; invalid values are rejected) defaults to `LossySources`.
`replayGain` (`off`|`track`|`album`, lossy targets only; invalid values are rejected) defaults to `ReplayGain`.
`splitCueSheets` (bool) cuts single-file albums with a matching `.cue` sheet into tracks. For lossy targets it
defaults to `SplitCueSheets`; for FLAC it defaults to `Tools.FFmpeg.Flac.Cue` being `split`.
`maxArtworkSize` (integer 0 or 64-8192, MP3 only) scales larger embedded pictures to fit and defaults to
`Tools.FFmpeg.Mp3.MaxArtworkSize`; 0 keeps original artwork.
`preset` (string) names a `Conversion.Presets` entry. It fills only the options the request omits, including
`target`; an explicit `target` different from the preset's, or an unknown preset name, fails the request.
`bitrate` defaults to `Tools.FFmpeg.Opus.BitrateKbps` or `Tools.FFmpeg.Aac.BitrateKbps` and is rejected for FLAC/MP3.
`flac` (object, FLAC output only) overrides members of `Tools.FFmpeg.Flac` for this request alone, for example
`{"SampleRateMode":"keep","Channels":{"Downmix":"stereo"}}`. Its shape and value ranges are those of the
configuration section; members that are omitted keep the configured values. An unknown member, an invalid value or a
non-FLAC `target` rejects the request, and the configuration file is never written. Feature `convert.flac-settings.v1`
advertises it; the effective overrides are recorded as `flacOverrides` in `conversion-audit.json`.
A run that finishes with recorded failures reports `completed.status` `failed` (exit code 1) while its verified
outputs stay installed; `conversion-audit.json` has `status: completed-with-errors` and lists each failed file.
Older v1 workers ignore these fields, so clients must not rely on them without a matching worker build.

For repair, the optional `ready.features` entry `repair.categories.v1` advertises category support. Clients that
depend on category restrictions must check this **before** sending a request: older v1 workers may ignore new fields.
Clients using the existing request need not change. Example (valid for `preview` and `run`):

```json
{"protocolVersion":1,"requestId":"check-7","type":"preview","operation":"repair","parameters":{"inputPath":"D:\\Music","repairCategories":{"metadata":"off","integrity":"detect","container":"detect"}}}
```

`metadata` and `integrity` take `off`, `detect` or `fix`; `container` and `decode` take `off` or `detect`.
Each field overrides its `RepairCategories` configuration member, otherwise the built-ins are `fix/off/off/off`.
An empty or omitted `rules` array does not widen these modes. A filter naming a rule from a disabled category, an
all-off selection, or an invalid mode is an error. Detection alone cannot authorize an edit. Structural inspection
does not imply a full decode. A non-default category selection produces a [schema-3 repair report](../schemas/repair-report-v3.schema.json);
default categories retain schema 2. With `integrity: "fix"`, only `mp3.leading-data` and `mp3.trailing-data` can
remove unframed edge bytes, and only after exact frame-boundary, byte-preservation and strict PCM checks pass;
recognized trailing ID3v1/APE tags are retained, and a leading Xing/Info/VBRI carrier is review-only. This adds no
worker field and does not change protocol version. Source and installation safety apply to both.

Workers advertising `repair.paths.v1` accept `repairPaths` on repair preview/run: 1-10000 source-relative
FLAC/MP3 file or album paths, using `/` separators. Absolute paths, traversal, duplicates, missing/unsupported
targets and selections containing no included supported audio are errors. The field is rejected on other operations
and cannot be combined with `catalogLibraryId`/`catalogFindingCodes`. Selected audio receives fresh inspection;
unselected companions in repaired folders may be copied unchanged. Source-tree safety checks still apply.
Reports add `inspectionScope: "selected-paths"` and `pathSelection: {paths, unselectedFilesInspected: false}`.
The job invocation retains paths on resume. Clients must check this feature before sending a targeted request,
and separately check `repair.categories.v1` when depending on category restrictions.

Workers advertising `repair.flac-recovery.v1` accept `recoverFlac: true` for a single preview or run.
Clients must check this feature before sending the field. Integrity must also be `detect` (report only)
or `fix` (allow verified copies). The request is preserved on resume, not saved to configuration.
Schema-3 reports mark the opt-in with `recoverFlac: true`; an installed proof can use
`original-streaminfo-md5-and-complete-unchanged-frames` when the original cannot be strictly decoded.
The option never re-encodes audio, and ambiguous or unauthenticated files are not changed.

Feature `repair.catalog-findings.v1` advertises optional catalog-guided candidate selection. Supply both
`catalogLibraryId` and a non-empty `catalogFindingCodes` array to `repair`; codes match exactly. The selected
catalog must be active, have a committed full scan, and identify the same source root as `inputPath`. Findings only
narrow the files that receive ordinary fresh repair inspection; they do not prove a defect or authorize an edit.
Preview and reports label the partial scope and state that unselected files were not inspected. A resumed
catalog-guided repair is rejected if the catalog generation has changed. Clients must check the feature before use:

```json
{"protocolVersion":1,"requestId":"catalog-repair-1","type":"preview","operation":"repair","parameters":{"inputPath":"D:\\Music","catalogLibraryId":"c0a80123-4567-489a-bcde-123456789abc","catalogFindingCodes":["MISSING_TITLE"]}}
```

`initializeConfig` creates a new configuration from the backend defaults/template using the selected output and
library paths. It refuses to overwrite an existing file; when `configPath` is omitted, the backend's per-user
configuration path is used.
`initializeDefaultConfig` creates an editable configuration without preset library/output paths, using the shipped
commented template when valid and built-in defaults otherwise. It also refuses to overwrite an existing file.

Feature `duplicates.libraryIds.v1` advertises stable-ID selection from the shared SQLite catalog. Feature
`catalogs.inventory.v1` advertises `listCatalogs`, whose output contains one JSON record per line.
If catalog reconciliation would remove more than 20% of currently present files or more than 500 files, the request
must set `allowMassRemoval: true`; the publication transaction rechecks the threshold and fails closed otherwise.
A refused request fails with completion diagnostic code `catalog-mass-removal-required`, whose `path` is the library
root; the shared catalog is unchanged. Clients may offer an explicit one-off retry with `allowMassRemoval: true`.
Inventory records include `libraryId`, `name`, `sourcePath`, `catalogPath`, `status`, `reason`, `contentKey`,
`active`, `albumCount`, `trackCount`, `generation`, `lifecycleState`, `configuredState`, `lastFullRunUtc` and
`conflicts`. `ready` identifies an active committed full snapshot with an available source and no configured root
mismatch. Other rows have `invalid`, `not-scanned`, `source-missing`, or `forgotten` status and are not selectable
for matching. Saved libraries remain in inventory when disabled or removed from Settings. Configured-only entries
are also emitted with their configured `libraryId` and generation `0`; their `conflicts` list exposes overlapping
configured and saved roots. Conflict paths are resolved by the backend, including filesystem aliases when the
platform can canonicalize them. For an approved saved conflict, use the matching saved inventory record's
`generation`; a conflict item itself does not carry a generation.

Feature `catalogs.maintenance.v1` advertises `forgetCatalog` and `deleteCatalog`; clients must check it before sending
either operation. Both require the current inventory generation, and fail if it changed or an unfinished catalog job
for that library remains registered. Forgetting changes lifecycle state so the collection is excluded from duplicate matching, but
retains all its database rows and continues reserving its root against overlapping catalog registration. Deletion
requires a new `backupPath` outside the live database and all configured/saved source roots. The backend validates and
creates a consistent SQLite backup first, then transactionally deletes the selected library and cascaded records;
the root reservation is released only after deletion succeeds. Deletion does not touch source files or external
JSON/archive exports. Removing a library entry from Settings alone only removes its default selection and never
changes the saved catalog.

Feature `database.maintenance.v1` advertises the database operations; clients must check it before sending any of
them. Each emits one JSON record per line on the stdout output event, identified by `type`:

| Operation | Record `type` | Fields |
|---|---|---|
| `databaseInfo` | `databaseInfo` | `databasePath`, `exists` (false before the first catalog build; counts and sizes are then zero), `fileBytes`, `walBytes`, `pageSize`, `pageCount`, `freelistCount`, `journalMode`, `schemaVersion`, `createdUtc`, `sqliteVersion`, `activeCollections`, `forgottenCollections`, `runs`, `currentAlbums`, `currentFiles`, `removedAlbums`, `removedFiles` |
| `checkDatabase` | `databaseCheck` | `ok: true`; integrity or foreign-key failures complete as `failed` with a diagnostic |
| `backupDatabase` | `databaseBackup` | `backupPath` |
| `catalogStatistics` | `catalogStatistics` | `albums`, `files`, `totalBytes`, `totalDurationSeconds`, and count maps `formats`, `sampleRates`, `bitDepths`, `channels`, `missingTags`, `findingSeverities`, `findingCodes` over current records |
| `missingFiles` | `missingFiles` (one per collection) | `libraryId`, `name`, `sourcePath`, `rootAvailable`, `checked`, `savedFiles`, `missing`, `missingPaths` (at most 1000), `truncated` |
| `catalogFailures` | `catalogFailures` (one per collection) | `libraryId`, `name`, `sourcePath`, `failed`, `failures` (at most 1000: `path`, `album`, `stage`, `code`, `message`, `runId`, `firstFailedUtc`, `lastFailedUtc`, `attempts`, `hasPreviousRecord`), `truncated` |
| `optimizeDatabase` | `databaseOptimized` | `bytesBefore`, `bytesAfter` (database plus WAL) |
| `relocateCatalog` | `catalogRelocated` | `libraryId`, `previousPath`, `sourcePath`, `generation` |
| `pruneCatalog` | `catalogPrune` | `libraryId`, `preview`, `files`, `albums`, `runs`, `generation`; `backupPath` when run |
| `restoreDatabase` | `databaseRestored` | `restoredFrom`, `backupPath` |

Info, check, statistics, missing-file and failure checks are read-only; `missingFiles` only tests whether saved paths exist
and reports `rootAvailable: false` without checking files when the root is unreachable. Backup paths must be new
files outside the live database and all configured/saved source roots; the backup is validated after creation.
`optimizeDatabase` runs `ANALYZE`, `PRAGMA optimize` and `VACUUM`. `relocateCatalog` repoints an active saved
collection to `newRoot` after the folder was moved, keeping its history; the new root must not overlap another
configured or saved collection. It does not edit Settings; clients update the matching `MediaDirectoryList`
entry themselves. `pruneCatalog` is the only database operation accepting `preview`, which counts without changing
anything. A run requires `backupPath`, creates the backup first and then removes removed-file/album history and scan
runs no longer referenced, except the latest committed run and latest full run, and advances the collection generation; exports made from
pruned runs can no longer be verified
against the database. `restoreDatabase` validates `restorePath`, first backs up the live database to `backupPath`,
then replaces it; on failure the live database is unchanged. Optimize, relocate, prune and restore are refused
while an unfinished catalog job is registered. None of these operations touch source audio or external exports.

Configuration operations target that same per-user file unless `configPath` selects another path. A read returns
`schemaVersion`, the resolved absolute path, `exists`, a content `revision`, and the parsed configuration. A missing
file returns built-in defaults with revision `"missing"` and is not created by reading or validation. A patch is a JSON
object matching the configuration structure. Version `1.2.0` snapshots group settings under `Library`, `Scan`,
`Conversion`, `Repair`, `Duplicates`, `Performance`, `Logging` and `Tools`; `Version` remains top-level.
Legacy flat files are still read, and legacy flat patches are routed into a group already present in the file.
Objects merge recursively, so members the patch omits and unknown members keep their text and comments.
The exception is `Tools.FFmpeg.Flac.ExtraEncoderOptions` / `Mp3.ExtraEncoderOptions`: each map replaces as a whole,
and `{}` clears its options. All entries are validated against a per-format integer allowlist; arbitrary arguments,
paths, stream mapping and filter strings are not accepted. Any other value,
including the lists `Library.MediaDirectoryList` and `Scan.CatalogExtensions`, replaces the existing value as a whole, so comments and
unknown entries inside a replaced list are not kept. Validation applies the patch to the loaded JSONC file and runs backend validation without writing. Saving requires the
exact revision returned by the latest read; changed files fail with a conflict and must be reloaded. Saving from a
missing snapshot creates a file from built-in defaults plus the patch and has no prior file to back up. An explicit
`initializeDefaultConfig` instead creates the editable file from the shipped commented template when valid (built-in
defaults otherwise) and refuses to overwrite an existing file. Replacing an existing file preserves other comments and
unknown keys, keeps unchanged text, atomically replaces the file, and retains the prior file as `<config>.bak`. The
backend owns the serialization and validation; clients should not write the file directly.

`checkConfigurationUpgrade` checks an **existing** file against the selected executable's shipped
template without writing. Its JSON output contains `path`, `revision`, `installedVersion` (`"unversioned"`
if absent), `targetVersion`, and `needsMigration`. Missing template keys can require migration even at the
same version. `migrateConfiguration` recomputes and validates the merge, checks `configRevision`, and returns
a normal saved configuration snapshot. Preserve the checked target and revision when confirming. Unknown
versions, invalid inputs or stale revisions fail without replacing the file. The `.bak` is refreshed only
when the file changes. The `1.2.0` migration regroups known flat keys, migrates the encoder alias and removes the
unused quality-metrics key while preserving effective values and unknown fields/comments.
`Version` is managed by migration; a normal patch may echo but not change it.

Duplicate review is a two-request flow: run `duplicates` with a new `reportPath`, inspect the schema-v1 report, then
send selected album paths in `duplicateQuarantinePaths`. The backend recomputes the groups and validates the choices
against the current scan. Quarantine requires `outputDirectory` (or configured `OutDirectory`) and at least one active
source library in `MediaDirectoryList`. Selected albums are copied to `quarantine` and verified; source libraries are
never modified. Every group must keep at least one album, or the whole request fails with
`duplicate-selection-invalid` before any copy. The obsolete `duplicateSelectionAction` field is rejected, including
the old `"copy"` value; clients should omit it. Catalog JSON and databases are not updated; scan again after a copy.
The report shape is defined by the [duplicate-report v1 JSON Schema](../schemas/duplicate-report-v1.schema.json).
Its optional group `albumDetails` field contains probe-time folder entries and track metadata; consumers must allow
older reports without it, and partial details in stopped/failed reports. Each track's `current` is null when missing,
otherwise it contains file bytes/duration/container, human-readable `audio` values (`unknown` is not known-equal),
the audio stream count and scoped current tags. Its nullable `scan` uses the
[catalog v2 record](../schemas/media-catalog-v2.schema.json#/$defs/mediaRecord): artwork descriptors, raw tag
frames/encodings, integrity/findings and hashes there are explicitly scan-time evidence. No artwork image bytes or
fresh audio/hash verification is included in `scan`. With optional `recursive: true`, `entries` covers every nested
folder using album-relative paths, without following links; non-audio regular files include current `sha256` for
content comparison. Inspection/hash failures fail the operation, not a success-shaped partial inventory.
Optional `nestedTracks` contains current metadata for nested CD/bonus audio (`scan: null`), separate from the
matcher tracks and never additional confidence or selection evidence. These tracks may be displayed by relative
path with an explicit non-matcher label. Matcher-track alignment must use the direct pair's `trackPairs`, not
filenames or transitive group membership. Older reports without `recursive: true` cover immediate entries only.

## Events

The worker first emits a `ready` event with `protocolVersion` and the supported operation names in `capabilities`:
`convert`, `catalog`, `duplicates`, `listCatalogs`, `repair`, `initializeConfig`, `initializeDefaultConfig`,
`readConfiguration`, `validateConfiguration`, `saveConfiguration`, `checkConfigurationUpgrade`, and
`migrateConfiguration`, plus `listUnfinishedWork`, `resume`, `dismissUnfinishedWork` and `retryFailedItems` on
workers with `jobs.resume.v1`. Clients must check that the requested operation
is advertised before writing its request; a v1 worker may support only a subset. For each accepted request
it emits `started`, zero or more `progress` and `output` events, then `completed`. Invalid or unsupported requests
emit `error` with a message and do not start an operation. Every subsequent event carries the request's `requestId`.
`completed.status` is `succeeded` or `failed`, with the command's `exitCode`. Workers advertising
`operation.pause.v1` may also report `paused` (exit code 3) and add the run's `jobId`; see
[Pause and unfinished work](#pause-and-unfinished-work).
Non-paused completions may additionally carry `diagnostics`, an array of
`{code, message, path?, actions: string[], recovery?}`. These are request-local backend error details,
not text parsed from logs. `path` identifies the affected location; it grants no filesystem access.
`recovery: "chooseOutput"` means a client can ask the user to select another output root and then request a
fresh preview. It never authorizes deleting, moving or clearing previous outputs or source files.
Other errors have no recovery field. At most 34 details are returned, including any overflow/exception notice;
the complete session log remains authoritative for additional diagnostics. Older workers may omit the array
or return no detailed error; clients must retain their stderr and show an explicit fallback rather than inventing a cause.
Clients must validate these optional fields and ignore unknown additive completion fields.

Progress messages are informational text; clients must not parse them as stable fields. Output text is captured
stdout from the existing CLI operation. Error and warning diagnostics are emitted on stderr and also recorded in the
session log.

### Structured progress

Workers advertising `progress.structured.v1` in `ready.features` add an optional `progress` object to existing
`progress` events. Protocol version remains 1 and `message` is retained for older clients. Negotiate the feature;
do not extract counts or percentages from `message`. Configuration requests need not emit progress.

| Field | Meaning |
|---|---|
| `phase`, `label`, `unit`, `detail` | Stable stage key; readable label, counter unit and optional activity text |
| `phaseId`, `sequence` | Positive integers identifying a stage instance and increasing event order within one request; reset for the next request |
| `state` | `running`, `finished` or `stopped`; finishing a stage is not whole-operation success |
| `completed`, `total` | Nonnegative processed-work count and known total, or `null` when unknown |
| `elapsedMs`, `phaseElapsedMs` | Request and stage elapsed milliseconds; elapsed time does not advance counters |
| `etaMs` | Current-stage estimate, or `null`; available after five seconds with nonzero completed work and known remaining work, or (unknown total) a nonzero `estimatedFraction` below 1 |
| `estimatedFraction` | Optional, only while `total` is `null`: monotonic coarse layout estimate in `[0,1]` (scan discovery: share of sibling library folders entered; not a count). Absent when no estimate exists |
| `overallFraction` | Monotonic weighted-stage **estimate** in `[0, 0.99]`, not a measured time/completion percentage. A `resume` starts it from the saved job's completed share of its per-item stage budget |
| `item` | Optional `{path, stage, index?, total?, fraction?}`; the fraction is measured encoding work, or repair strict-decode input bytes, in `[0,1]`, not installation |

Counts/times/IDs are nonnegative integers (IDs are positive). Item paths are display context, not authority to open or
modify a file. Audio operations use library-relative paths; catalog loading/comparison may identify album paths.
Parallel scan/repair item details identify a representative latest active file, not a sequential track or an exact
active-worker count. A recently measured repair file remains the item while it keeps reporting. A fraction is omitted
if its measurement becomes stale.
Reused scan records and unchanged database records still count as processed work.

Active stages emit roughly one-second heartbeats even while counts pause during a long file, decode, database
checkpoint or verification. Unknown totals have no invented denominator; finishing such a weighted stage consumes its
stage budget. Nested work takes display precedence over older parent heartbeats. Successful/failed stage exits emit
`finished`/`stopped` snapshots; process termination need not emit a final snapshot.

The fixed budgets below are heuristic shares, not runtime predictions. Values are fractions of the whole operation;
budgets total `0.99`, reserving success for `completed.status`. Skipped stages do not receive fabricated item counts;
unused budget can make the final successful completion jump. A client displays 100% only after authoritative success
(including a successful preview), never because a track encoded or a stage finished.

| Operation | Stage budgets |
|---|---|
| Convert | `conversion.discovery` .05, `conversion.planning` .05, `conversion.execution` .85, `conversion.finalization` .04 |
| Convert preview | discovery .20, planning .79 |
| Scan | `scan.discovery` .05, `scan.collection` .05, `scan.metadata` .70, `scan.publication` .19 |
| Catalog inventory | `catalog.inventory` .99 |
| Duplicates | `catalog.loading` .10, `catalog.validation` .10, `duplicates.indexing` .10, `duplicates.candidates` .10, `duplicates.matching` .25, `duplicates.comparison` .25, `duplicates.report` .09 |
| Selected quarantine | Duplicate budgets multiplied by .40, plus `quarantine.copy` .594, accumulated across selected albums |
| Repair | `repair.discovery` .05, `repair.inspection` .35, `repair.planning` .10, `repair.installation` .45, `repair.finalization` .04 |
| Repair preview | discovery .10, inspection .70, planning .19 |

`scan.preparation` (cache loading) and `quarantine.inventory` provide heartbeat/activity context without an additional
budget. `listCatalogs` emits `catalog.inventory` with an unknown total and counts records emitted from the
shared catalog and configuration. No source audio is rescanned. Conversion execution combines installed-file counts with up to 80% of the current file's measured encoder
fraction; verification/installation remain separate and counters advance only after installation. Scan metadata/decode
counts span all batches of one library. Database record counts describe staged transaction processing, not committed or
published rows. Quarantine counts copy and verification file steps; successful receipts and source revalidation remain
required before stage completion. These events do not replace audit/scan/repair reports or change filesystem policy.

## Pause and unfinished work

Executed (non-preview) `convert`, `repair` and `catalog` runs are persistent jobs. When a run gets a job, the worker emits
`{type:"job", jobId, operation, resumed}` before its work starts; `completed` then carries the same `jobId` whatever
the status. Job ids contain only letters, digits, `-` and `_` (at most 96 characters). Job state is never written
inside a source library: a per-user registry lists jobs, and a convert or repair run keeps its journal inside its
output's in-progress marker.

**Pause** (feature `operation.pause.v1`). While a request is running, a client may write a control line on stdin
without waiting for completion:

```json
{"protocolVersion":1,"requestId":"c7f7","type":"control","action":"pause","scope":"album"}
```

`scope` is `album` (default: finish the album or folder in progress, then stop) or `item` (finish only the files
already being processed). Accepted requests emit `pauseRequested {scope}`; a second request can narrow `album` to
`item`. Control lines for unknown or non-pausable requests emit `error` and do not affect the run; a control line
for a request that has already completed is ignored. Only `convert`, `repair`, `catalog`, `resume` and
`retryFailedItems` runs can be paused. The run then ends with `completed.status: "paused"`, exit code 3 and its
`jobId`; completed outputs and the conversion in-progress marker are kept, and nothing is renamed or rolled back.
A catalog run publishes nothing until it completes; completed tracks are journaled at the requested profile and finished
batches checkpointed in the job state. The scan job is registered before folder discovery, and pause is checked
between filesystem entries during discovery and track collection as well as at metadata/decode work boundaries,
independently of the discovery batch threshold. Resuming a catalog run repeats folder and track inventory; valid checkpointed
records are reused. Resume progress events use the original operation's stage weights. Paused runs carry no
`diagnostics`. The backend also pauses on its own (same completion) when the output folder becomes
unreachable or its drive has less than 1 GiB free; the job's `pauseReason` is then `output-unavailable` or
`low-disk-space` instead of `user`. Journal/registry write failures log an error and request a safe stop with
`pauseReason: "job-state-write-failed"`; completed items whose evidence could not be saved may need to run again.
With `operation.error-policy.v1`, a run given `maxErrors` pauses with `pauseReason: "error-limit"` when that many
items failed in the session; a catalog run publishes nothing in that case.

**Catalog error policy** (feature `operation.error-policy.v1`). By default (`continueOnError` false) a catalog run that
cannot read a track publishes nothing and the previous catalog stays unchanged. With `continueOnError: true` it
publishes every readable track, keeps each unreadable track's previous record (and its album), records the tracks in
the database and completes as `failed` (exit code 1) with a `catalog-tracks-failed` diagnostic after committing. The
recorded failures are listed by `catalogFailures` and cleared when a later run of that collection reads the track.

**Unfinished work** (feature `jobs.resume.v1`). `listUnfinishedWork` completes with `output` text containing one JSON
record per line; ignore other lines. Each record has `jobId`, `operation` (`convert`, `repair`, `catalog`), `status`,
`input`, `output`, `created`, `updated` (UTC), `pauseReason`, `lastItem` (the item to redo first), `sessions`, `total`,
`completed`, `failed`, `suspects` (items active when two consecutive sessions stopped abnormally) and the replayed
`invocation`. Records may also include `failedItems` and `retryItems`, arrays of output-relative destination
identities. `failedItems` identifies the destinations that failed in a completed conversion; `retryItems` restricts a
paused/interrupted retry to its original failed-target set. They are informational and grant no filesystem authority.
Older v1 workers may omit either field; clients must ignore unknown additive fields.
`status` is `paused`, `interrupted` (the process stopped without pausing: crash, kill or power loss),
`failed`, `failed-items` (finished with failed files), `running` (owned by a live process) or, only with
`includeStale`, `stale` (the output no longer carries its in-progress marker, so the job cannot resume).

`resume` replays the job's original request with `resumed: true`: verified completed items are kept, and the item
that was active when the job stopped is processed again. `skipSuspect` leaves out the recorded suspects;
`acceptChanges` allows resuming after the output-shaping configuration changed (otherwise it fails).
`allowMassRemoval` authorizes a resumed catalog job's reconciliation above the safety threshold for that session only;
the saved request keeps its original value, so a later resume asks again. Workers advertise it with
`jobs.resume-mass-removal.v1`; clients must not send it to workers that do not advertise the feature.
With feature `jobs.resume-error-policy.v1`, `continueOnError` (and, only when it is `true`, `maxErrors`) replaces a
resumed convert or catalog job's whole error policy for that session; omitting `maxErrors` means no limit. Like
`allowMassRemoval`, the saved request keeps its original policy, and a later resume uses it unless overridden
again. The error policy is not part of the output-shaping check, so it never requires `acceptChanges`. Repair jobs
reject the fields. `retryFailedItems`
reruns only failed items of a `failed-items` job in update mode. `dismissUnfinishedWork` forgets the job state only; it
does not touch partial output or its marker. A `running` job cannot be resumed or dismissed.

## Cancellation and safety

On POSIX, the worker creates a process group containing its FFmpeg child; clients must signal the process group
(negative worker PID), not only the worker PID, to stop the encoder as well. On Windows, the worker and encoder share
a kill-on-close Job Object, so terminating the worker stops its child. Cancellation may leave already-installed,
verified outputs and crash-marker/temporary artifacts for inspection; it does not roll back completed work. The
backend remains responsible for source protection, validation, destination conflicts, and install-after-verification.
Clients must treat termination without a `completed` event as cancelled/indeterminate, never as success. A terminated
job run becomes `interrupted` unfinished work that can be resumed; prefer a pause control when the user wants to stop.

## Compatibility

Clients must check `protocolVersion` and capabilities at worker startup. Unsupported versions, malformed messages,
launch failures, stale configuration revisions, and exits without a completion event are errors. Protocol v1 is not a C++ ABI and exposes no
backend implementation headers.

Workers advertising `jobs.resume.v1` emit a `job` event and a completion `jobId` for every executed convert, repair
or scan run, and workers advertising `operation.pause.v1` may complete with `status: "paused"`. A client that
rejects unknown event types or completion statuses must be updated before it uses such a worker.
