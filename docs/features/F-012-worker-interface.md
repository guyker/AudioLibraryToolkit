# F-012: Headless worker interface

Status: experimental

## Behaviour
External applications and automation launch the executable with `--worker` and exchange versioned UTF-8 JSON Lines.
The toolkit supports conversion, cataloging, duplicate detection/quarantine, repair, template-based default
configuration initialization, revision-checked configuration read/validate/save, and explicit configuration
upgrade checks and migration (F-007). It validates requests and remains
authoritative for filesystem safety, audio verification and output
installation. It has no graphical, client-source or JavaScript runtime dependency.
The worker uses the same bundled FFmpeg policy as CLI/menu (F-013); startup library diagnostics stay on stderr.
Encoder overrides remain configuration settings subject to F-007 validation; conversion requests may additionally
set `unverifiedOutputPolicy` when `update: true`.
`listCatalogs` exposes saved SQLite catalog inventory by stable library ID, including collections disabled or removed
from Settings and the root conflicts that explain blocked overlapping registrations. `forgetCatalog` excludes a
collection from matching while retaining its rows and root reservation. `deleteCatalog` removes its rows only after a
validated backup of the shared SQLite database and a generation-checked transaction. Both operations preserve source
files and external exports; clients negotiate `catalogs.maintenance.v1`.
`catalog.replace.v1` allows a client to request whole-collection replacement only with the exact current saved
overlap IDs and generations plus a validated-backup destination; included files are reread. Scoped replacement
requires `catalog.replace-scoped.v1`.
`listCatalogs` includes configured-only rows with their configured IDs and resolved conflicts, enabling clients to
build this approval set before scanning. Replacement approvals and backup paths persist in the resumable catalog job.
Database operations (`databaseInfo`, `checkDatabase`, `backupDatabase`, `catalogStatistics`, `missingFiles`,
`optimizeDatabase`, `relocateCatalog`, `pruneCatalog`, `restoreDatabase`) report health, contents and missing
saved files, and maintain the shared SQLite database without touching source audio. Destructive operations require
a validated backup first; clients negotiate `database.maintenance.v1`.
`duplicates` accepts ready library IDs for SQLite matching; optional JSON exports are not inputs.
Catalog `groupOverrides` can opt in or out of raw tags, validation findings, integrity decoding and signal analysis
for one run. `ready.features` advertises `catalog.group-overrides.v1`; clients relying on the field must check it
because older v1 workers may ignore unknown parameters. The mandatory duplicate-matching groups remain selected,
signal requires integrity, and records declare their actual extraction coverage.

Worker requests and CLI commands share typed application-service dispatch. Conversion and repair offer non-mutating
previews; catalog export preview reads committed snapshots and reports filters/counts/sample records/group coverage
without writing. Execution re-prepares before writing. Repair clients can negotiate the `repair.categories.v1` feature
and supply per-request categories; older requests work unchanged. With `integrity: "fix"`, the existing repair
category selection enables proof-gated MP3 edge-junk removal without adding a wire field or changing protocol v1.
Clients offering opt-in FLAC recovery check `repair.flac-recovery.v1` before sending `recoverFlac: true` (F-011).
Clients targeting failed tracks or album folders check `repair.paths.v1` before sending `repairPaths`.
The selection is validated, freshly inspected and retained on resume without widening scope; it cannot combine with
catalog finding selection (F-011). Category restrictions remain independently feature-negotiated.
Configurable catalog export clients check `catalog.export-options.v1`; the base operation remains advertised as
`catalog.csv-export.v1`.
Clients supply explicit MP3 tag choices and album paths for confirmed duplicate quarantine copies. Duplicate review
never changes source libraries; the obsolete `duplicateSelectionAction` request field is rejected.
Configuration initialization uses supplied paths or creates an editable blank config from its shipped template and
refuses to overwrite an existing config. Configuration snapshots and validation do not create missing files. Saving
edits from a missing snapshot creates a file from built-in defaults without a backup; explicit default initialization
instead uses the shipped commented template when valid and refuses to overwrite. Patches are validated by the backend,
merge object settings member by member (lists are replaced whole), preserve comments and unknown keys outside replaced
values, reject stale revisions, and atomically replace the file. Replacing an existing file retains a recovery backup.

`progress.structured.v1` adds optional typed phase counts, timing, representative item context and a labeled
weighted-stage overall estimate to progress events, retaining `message` and protocol v1. Estimates advance from work,
not a timer, and reserve 100% for successful request completion. The public protocol owns the schema and budgets.
Resumed requests use the original operation's stage weights. Long stages emit heartbeats; a finished stage, encoded
track or staged database record is not installed-operation success.
Catalog inventory reports inspected collections and batch-scoped album-record progress without rescanning audio.
Non-paused completions include optional typed diagnostics with the actual error, affected path and known remediation.
Conversion/catalog track failures identify the actual source file, allowing reviewed repair handoffs even when a
continue-on-error run completes; the bounded diagnostic sample is not a full failure inventory.
Configuration errors retain their ordinary CLI stderr text and also become worker diagnostics. The public protocol
owns the additive schema; clients need not parse log wording. Recovery hints authorize only selecting a different
output root followed by a fresh preview, never deleting or moving source/output content.
Conversion `update` trusts only completed schema-v2 audits matching source/output roots, target and profile; it
requires `unverifiedOutputPolicy: "rebuild"|"keep"` when existing outputs cannot be verified and reports orphans
without deleting them (F-001, F-003).

## Entry points
- `AudioLibraryToolkit --worker` → `AudioLibraryToolkit/src/app/AudioLibraryToolkitMain.cpp#RunWithArguments`
- Request validation and events → `AudioLibraryToolkit/src/app/WorkerProtocol.cpp#WorkerProtocol::Run`
- Shared CLI/worker dispatch → `AudioLibraryToolkit/src/app/ApplicationServices.cpp#ApplicationServices::Run`

## Design and knowledge
- DESIGN: `AudioLibraryToolkit/DESIGN.md` → Headless worker boundary; Threading and process lifetime
- Protocol: `docs/api/worker-protocol-v1.md`; duplicate reports: `docs/schemas/duplicate-report-v1.schema.json`
- Configuration: F-007; conversion and tag decisions: F-002; duplicate review: F-005; pause, resume and unfinished
  work (control line, `job` event, `paused` status): F-014

## Acceptance checks
- [x] The worker announces protocol version 1 and supported operations; clients reject unadvertised operations before
      sending requests. Malformed requests and incompatible versions return explicit errors without starting work.
- [x] Worker requests and CLI commands use the same typed application-service dispatch without synthesizing CLI arguments.
- [x] Conversion worker requests validate the update-only `unverifiedOutputPolicy` field and pass rebuild/keep choices
      into the shared conversion planner.
- [x] MP3 worker conversion validates explicit tag-issue choices; supported choices are applied, while invalid values
      return an explicit request error.
- [x] CTest `worker-protocol` (`tests/worker_protocol.py`) verifies request validation, initial config creation/refusal to overwrite,
      successful dry-run repair, acceptance of MP3 edge rules, and validation of the opt-in FLAC recovery field.
- [x] Worker configuration read/validate/save verifies missing-file defaults without creation, validation failures,
      comment/unknown-key preservation (including inside merged nested objects), backup creation when replacing an
      existing file, and stale-revision refusal.
- [x] Default configuration initialization preserves the shipped comments, leaves paths unset, and refuses overwrite.
- [x] Conversion and repair expose non-mutating previews; catalog-export preview reads committed records without
      writes; execution rebuilds its plan before writing.
- [x] Failure diagnostics distinguish source-state and incomplete-output conversion blockers, survive configuration
      failures, and do not leak into the next request. Source/previous-output contents remain unchanged.
- [x] Worker duplicate requests reject the obsolete `duplicateSelectionAction` field and can only copy explicitly
      selected albums to quarantine; selection validation and copy leave all source files unchanged.
- [x] Windows conversion integration verifies tag resolution, preview non-mutation, and selected duplicate quarantine.
- [x] Windows configure/build/test/install work with client source absent.
- [x] Generated-fixture worker integration consumes events while stdin remains open for conversion/repair previews
      and runs, serial/parallel/cached multi-batch scans, duplicate matching/reporting, repeated import and selected
      multi-album quarantine. It checks catalog inventory readiness and multi-catalog matching alongside ordered
      request-local estimates/counts and unchanged source bytes/timestamps.
- [x] Generated-fixture worker coverage verifies saved/forgotten inventory, generation-checked forget/delete,
      validated backup before deletion, retained-root overlap diagnostics and source-file preservation.
- [ ] Worker replacement requires capability negotiation, exact live overlap IDs/generations, honors folder exclusions,
      rereads included files, backs up before atomic publication, rolls back failures, and preserves replaced source bytes.
- [x] Generated-fixture worker coverage (`test_worker_database_maintenance_operations`) verifies database info,
      check, statistics, missing files, backup, optimize, relocation, prune preview/backup-gated run and restore,
      and that source files are unchanged.
- [ ] Resumed conversion, scan and repair progress uses the original operation's stage weights and advances before
      success.

## Known limitations
- Conversion and repair previews are textual summaries, not persisted plan tokens; execution re-runs preflight before
  writing. Catalog export preview is read-only and likewise does not reserve a snapshot for a later run. Duplicate
  quarantine recomputes the groups and verifies selections against current results.
- Duplicate quarantine requires source-library roots in `MediaDirectoryList`; catalog-only configurations without
  active library roots can still detect and report duplicates, but cannot quarantine albums.
- Unspecified MP3 tag choices still obey `TagIssueResolution` (`"ask"` stops before writing; `"auto"` applies
  recommendations).
- The process protocol is not a C++ ABI. The internal static target is not an installed public SDK.
- Cancellation is process termination, not transactional rollback; already verified outputs can remain.
