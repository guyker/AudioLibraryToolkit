# AudioLibraryToolkit design

What the application is: components, flows, contracts and file formats. Rules for changing it live in
`.github/instructions/`; the reasons behind decisions live in `docs/knowledge/` (K-xxx); user-visible features are
tracked in `docs/features/`. Code is cited as `path#Symbol`.

## Purpose

`AudioLibraryToolkit` is a console utility for a local music library. It:

- converts audio to a separate output tree (configurable FLAC, default 16-bit / 44.1 kHz, or FLAC to MP3) without touching sources;
- repairs FLAC/MP3 metadata by default; opt-in stream fixes require strict proof of identical decoded audio in a separate output tree;
- catalogs libraries into a shared per-user SQLite database, with optional JSON and native FLAC archive exports;
- finds probable duplicate albums from the committed SQLite catalog in the interactive menu.
Explicit CLI commands and the versioned headless worker remain separate entry points; their duplicate operation
reads committed SQLite catalog snapshots.

## Component map

| Component | Files | Responsibility |
|---|---|---|
| Entry and orchestration | `src/app/AudioLibraryToolkitMain.cpp` | `wmain`/`main` → `RunWithArguments`; `RunLegacyMenu` (menu, previews, `RUN` confirmation, `ManualOperationSummary`); catalog, duplicate and catalog-management flows |
| CLI parsing | `src/app/CommandLine.cpp`, `include/app/CommandLine.h` | `ParseCommandLine` (CLI11) → `CommandLineOptions` |
| Application services | `src/app/ApplicationServices.cpp`, `include/app/ApplicationServices.h` | `ApplicationServices::Run` owns the shared non-interactive operation dispatch for CLI and worker requests; it delegates to conversion/repair components and narrow scan/catalog adapters |
| Worker protocol | `src/app/WorkerProtocol.cpp`, `include/app/WorkerProtocol.h` | `--worker` JSON Lines request validation and typed `CommandLineOptions` mapping; worker requests call the shared application-service dispatcher, not the CLI parser |
| Run logging | `src/app/RunLogging.cpp`, `include/app/RunLogging.h` | One console/file logger per process request, file-level override, active markers and retention |
| Configuration | `src/app/AppSettings.cpp`, `include/app/AppSettings.h` | `AppSettingsJson` load/save, defaults, process-wide instance; `MediaDirectoryElement` output naming |
| Conversion options | `include/conversion/ConversionOptions.h` | `AudioTarget` (Flac/Mp3), MP3 quality, downmix flag |
| Folder conversion | `src/conversion/FolderConvert.cpp`, `include/conversion/FolderConvert.h` | `FolderConvert::PrepareConversion` (plan) and `FolderConvert::ExecuteConversion` (run, audit report, markers) |
| File conversion | `src/conversion/MediaConversionTask.cpp`, `include/conversion/MediaConversionTask.h` | `MediaConversionTask`: quality gate, FFmpeg child process, output verification, sidecar, audit, installation |
| MP3 tags | `src/metadata/Mp3TagMetadata.cpp`, `include/metadata/Mp3TagMetadata.h` | TagLib maps source FLAC comments into ID3v2.4 and reads MP3 ID3 properties for preservation auditing |
| MP3 tag issues | `src/metadata/Mp3TagIssues.cpp`, `include/metadata/Mp3TagIssues.h` | Detects MP3 tag issues, lists resolution choices (recommended first) and applies the selected resolutions to source comments |
| Metadata repair | `src/repair/AudioRepair.cpp`, `include/repair/AudioRepair.h`, `src/repair/RepairRules.cpp`, `include/repair/RepairRules.h` | `RepairRules::Analyze` detects FLAC/MP3 metadata defects and plans byte-range edits; `AudioRepair::Prepare` plans repairs; `AudioRepair::Execute` stages, verifies and installs repaired copies and `repair-report.json` |
| Stream and container checks | `src/repair/RepairIntegrity.cpp`, `FlacFrameScanner.cpp` and `Mp3FrameScanner.cpp` in `src/repair`, `src/media/DecodeAnalyzer.cpp` | `AnalyzeSelected` resolves findings and edit ranges; native scanners check structure without decoding; `PrepareProof` / `VerifyProof` enforce strict PCM identity for FLAC edits |
| Metadata archive | `src/metadata/FlacMetadata.cpp`, `include/metadata/FlacMetadata.h` | `FlacMetadata::Save` / `FlacMetadata::Verify` byte-exact archive as binary `.flac-metadata` or `.flac-metadata.json` (readable scan-schema metadata + Base64 archive; only the archive is verified); scan optionally writes binary metadata-only archives for native FLAC |
| Preservation audit | `src/metadata/PreservationAudit.cpp`, `include/metadata/PreservationAudit.h` | `PreservationAudit::Compare` (tags, pictures, chapters, opaque blocks), `PreservationAudit::VerifyCopy` |
| FFmpeg library access | `src/platform/FFmpeg.cpp`, `include/platform/FFmpeg.h`, `include/platform/FFmpegWrapper.h` | `FFmpeg::GetFFprobeMetadataAPI` (conversion/duplicate re-probes) and the process-wide log callback |
| FFmpeg runtime | `src/platform/FFmpegRuntime.cpp`, `include/platform/FFmpegRuntime.h` | `ValidateLibraries` checks loaded library identity/location; `ResolveEncoder` selects and preflights the app-relative encoder or an explicit absolute override |
| Catalog metadata | `src/metadata/TagLibReader.cpp`, `include/metadata/TagLibReader.h`, `include/catalog/MediaRecord.h`, `include/catalog/CatalogExtractionSelection.h`, `src/catalog/MediaRecordJson.cpp` | Read-only TagLib extraction, mandatory and optional extraction groups, group coverage, normalized multi-value tags, source-scoped raw tags, picture descriptors, and schema-v2 JSON |
| Track/album model | `src/media/MediaTrack.cpp`, `include/media/MediaTrack.h`, `include/media/MediaInformation.h`, `include/media/MediaAlbum.h` | `MediaTrack` (legacy probe parsing/comparison), `FFprobeOutput`, `MediaAlbum` |
| Catalog database | `src/catalog/CatalogDatabase.cpp`, `include/catalog/CatalogDatabase.h` | Shared SQLite catalog (v3/v4), stable library IDs, transactional full and scoped publications and library inventory |
| Catalog export | `src/app/AudioLibraryToolkitMain.cpp#ApplicationServiceOperations::ExportCatalogCsv` | Reads selected committed snapshots; previews counts/sample records/coverage or exports selected fields and filters as staged CSV tables or JSON, without reopening source audio |
| Album collection | `src/catalog/AlbumCollection.cpp`, `include/catalog/AlbumCollection.h` | Discovery (`AlbumCollection::LoadAlbumsCo`), metadata import/cache reuse, JSON save/load, `AlbumCollection::ExportToDatabase` |
| Duplicate matching | `src/duplicates/DuplicateMatcher.cpp`, `include/duplicates/DuplicateMatcher.h` | `DuplicateMatcher::FindDuplicates`: aliases, candidate indexes, pair evaluation, confidence and grouping |
| Exact track duplicates | `app/AudioLibraryToolkitMain.cpp#ApplicationServiceOperations::FindCatalogTrackDuplicates` | Separate report-only comparison of stored whole-file and verified PCM hashes; never decodes source audio or feeds album quarantine |
| Duplicate comparison output | `src/duplicates/DuplicateComparison.cpp`, `include/duplicates/DuplicateComparison.h` | Pure descriptions of current album snapshots and scan-time pair evidence; stable group-local album numbers |
| Duplicate review | `src/duplicates/DuplicateReview.cpp`, `include/duplicates/DuplicateReview.h` | Per-group copies revalidate file identity and re-extract/rematch the remaining group after confirmation; verified whole-folder copies to `OutDirectory/quarantine`; sources remain read-only |
| Output layout | `include/common/OutputLayout.h` | Shared operation/library path mapping for menu and CLI output |
| Platform adapters | `src/platform/PlatformUtils.cpp`, `include/platform/PlatformUtils.h` | Per-user config location, UTF-16/UTF-8, `PlatformUtils::WindowsLongPath`, `PlatformUtils::OpenDirectory` |
| Utilities | `src/common/CommonUtils.cpp`, `include/common/CommonUtils.h`, `include/common/BoundedTaskRunner.h`, `src/common/JsonUtils.cpp`, `include/common/JsonUtils.h` | UTF-8 path helpers, coroutine `Generator`, bounded task runner, JSON helpers |
| Persistent jobs | `src/common/JobJournal.cpp`, `include/common/JobJournal.h`, `src/app/JobInvocation.cpp`, `include/app/JobInvocation.h` | `Jobs::JobRun` record/journal per executed convert/repair/scan run, `Jobs::PauseController` (Ctrl+C, worker control, resource checks), `ScopedJobActivity` (sleep prevention); `JobInvocation` serializes the request replayed by resume |
| Legacy (unused) | `FolderConvert::ConverAudioFolder`, `FolderConvert::ConverAudioFolder2`, `MediaConversionAsyncTask` | In-place conversion paths with no caller outside themselves; not part of any current flow |

## Data flow

```mermaid
flowchart LR
    CLI[CLI command] --> RWA[RunWithArguments]
    RWA -->|no arguments| Menu[RunLegacyMenu]
    Worker[WorkerProtocol] --> AS[ApplicationServices::Run]
    RWA -->|subcommand| AS
    AS --> CFG[AppSettingsJson]
    subgraph Convert
        PC[PrepareConversion] --> EC[ExecuteConversion]
        EC --> MCT[MediaConversionTask]
        MCT -->|spawn| FF[ffmpeg executable]
        MCT --> FM[FlacMetadata sidecar]
        MCT -->|MP3 tag write| MT[Mp3TagMetadata / TagLib]
        MT -->|direct ID3 read| PA[PreservationAudit]
        MCT -->|other targets| PA
    end
    AS --> PC
    SRC[(Source library)] --> PC
    EC --> OUT[(OutDirectory/normalized-flac or converted-mp3/name)]
    AS --> AR[AudioRepair::Prepare / Execute]
    SRC --> AR
    AR --> FIXED[(OutDirectory/repaired-metadata/name)]
    AS --> SCAN[ScanFolderAndCreateJSON]
    SRC --> SCAN
    SCAN -->|read-only metadata| TAGLIB[TagLib]
    TAGLIB --> RECORD[MediaRecord]
    RECORD -->|schema v2| JSON
    SCAN -->|captured album records| DB[CatalogDatabase::Import]
    SCAN -->|optional export| JSON[(OutDirectory/catalog-json/library-identity-digest/media_out_*.json)]
    SCAN --> MANIFEST[(Run-scoped catalog report and export manifest)]
    DB --> SQL[(UserConfigDirectory/catalog.sqlite)]
    SQL --> MDUP[Interactive menu duplicates]
    SQL --> DUP[CLI/worker SQLite duplicates]
    SQL --> CSV[CLI/worker configurable CSV or JSON export]
    SQL --> TD[CLI/worker exact track-duplicate report]
    DUP --> REP[Console report / open folders]
    DUP -->|worker report and selected paths| QR[Recompute groups and validate selection]
    QR --> Q[DuplicateReview::ReviewGroup]
    Q -->|copy: verified copy; source unchanged| QUAR[(OutDirectory/quarantine)]
```

## Entry points

| Mode | Entry | Notes |
|---|---|---|
| `convert <input> [--to flac\|mp3\|opus\|aac] [--mp3-quality 0-9] [--bitrate N] [--downmix-to-stereo] [--overwrite\|--update] [--jobs 0-16] [--continue-on-error\|--stop-on-error] [--max-errors N] [--playlists\|--no-playlists] [--lossy-sources skip\|copy\|transcode] [--replaygain off\|track\|album] [--max-artwork-size 0\|64-8192] [--split-cue\|--no-split-cue] [--preset name] [--no-metadata-sidecar\|--metadata-sidecar none\|binary\|json\|both] [--output-dir]` | `RunWithArguments` → `ApplicationServices::Run` → `FolderConvert::ConvertAudioFolderToOutput` | Output `<root>/<normalized-flac\|converted-mp3\|converted-opus\|converted-aac>/<input folder name>`; `--no-metadata-sidecar` is valid only for an `optional` sidecar policy (K-038); `--metadata-sidecar` chooses the run's sidecar format (`none` rejected for `required`); `--jobs`/failure flags override `ParallelJobs`/`ContinueOnError` for one run; `--max-errors N` (with `--continue-on-error`) pauses the job after N failed files |
| `catalog <library-id-or-path...> [--profile standard\|verify\|analyze] [--include-group name] [--exclude-group name] [--store json,archive] [--full-rescan\|--deep] [--continue-on-error [--max-errors N]] [--allow-mass-removal] [--output-dir]` | `ApplicationServices::Run` → `ApplicationServiceOperations::Catalog` | Preflight selected roots together; publish each library independently to SQLite; optional extraction groups and JSON/FLAC archive exports; `--continue-on-error` publishes readable tracks and records unreadable ones |
| `catalog-export --library-id <id> [...] [--format csv\|json] [--include field] [--audio-format value] [--finding-code code] [--preview] [--output-dir]` | `ApplicationServices::Run` → `ApplicationServiceOperations::ExportCatalogCsv` | Read-only committed snapshot preview or configurable CSV/JSON export; refuses existing outputs and source/database overlap |
| `duplicates --library-id <id> ... [--open] [--report <file>]` | `ApplicationServices::Run` → `FindCatalogDuplicates` | Reads committed SQLite snapshots; `--report` writes a new JSON report; opens folders only with `--open` |
| `track-duplicates --library-id <id> ... --report <file>` | `ApplicationServices::Run` → `FindCatalogTrackDuplicates` | Reports exact byte/PCM track matches from stored SQLite hashes; unavailable hashes remain insufficient evidence |
| `catalogs` | `ApplicationServices::Run` → `ApplicationServiceOperations::ListCatalogs` | Lists SQLite catalog readiness and stable library IDs |
| `repair <input> [--output-dir] [--overwrite] [--rules <ids>] [--metadata-mode/--integrity-mode/--container-mode/--decode-mode]` | `ApplicationServices::Run` → `AudioRepair::Prepare` → `AudioRepair::Execute` | `<output root>/repaired-metadata/<input folder name>`; output root is `--output-dir`, else `OutDirectory` |
| `resume <job-id> [--jobs N] [--skip-suspect] [--accept-changes]`; `jobs list [--all] [--json]\|dismiss <id>\|retry <id>` | `ApplicationServices::Run` → `resumeJob` → replayed request; `jobs` → record list/removal or update-mode rerun of failed items | Persistent jobs (F-014); per-user registry, journal inside the output marker |
| No arguments | `RunLegacyMenu` | 1 Convert library, 2 Catalog library, 3 Find duplicate albums, 4 Inspect & repair files, 5 More tools (Unfinished work / Manage catalogs); operations use active `MediaDirectoryList` entries |
| `--worker` | `WorkerProtocol::Run` → `ApplicationServices::Run` | Version-1 JSON Lines process boundary for external clients; typed worker requests and CLI commands share operation dispatch |

All commands accept `--config <file>` and `--log-level info\|debug\|trace`. Exit code is 0 on success, 3 when a
convert/repair/scan job paused (resumable), and another non-zero value on any failure.

### Headless worker boundary

External clients launch the executable with `--worker`; protocol v1 is documented in
`docs/api/worker-protocol-v1.md`. JSON Lines on stdout carry
the ready handshake, progress, captured command output, and completion/error events; logging remains on stderr and in
the per-user session log. The worker validates typed operation requests and maps them to `CommandLineOptions`; CLI
and worker requests share `ApplicationServices::Run`. Worker preview requests for conversion and repair prepare
textual summaries without writing; execution re-prepares the operation before writing rather than trusting a stale
plan. The worker can initialize, read, validate and save backend configuration. The explicit `initializeDefaultConfig`
operation creates a blank editable file from the shipped commented template when valid, or built-in defaults otherwise,
and refuses to overwrite an existing file. Configuration snapshots return built-in defaults without creating a missing
file. Saving from that missing snapshot creates a file from built-in defaults without a backup. Writes require the
snapshot revision, apply the patch by top-level key (an object value such as
`MetadataSidecars` is merged member by member; any other value, including a list, replaces the existing value),
validate through `AppSettingsJson`, preserve JSON comments and unknown keys outside replaced values, create a `.bak`
recovery copy when replacing an existing file, and atomically replace the file. A stale revision or locked save fails
without overwriting newer configuration. The worker also accepts explicit duplicate selections for verified quarantine
copies; current matches and copy safety are revalidated by the backend. The obsolete `duplicateSelectionAction`
parameter is rejected. Unspecified MP3 tag choices retain the configured `TagIssueResolution` policy. Copy requests
require active source library roots in `MediaDirectoryList` and do not update catalog JSON or databases.

`listCatalogs` includes saved SQLite rows even when their source is disabled or absent from Settings and exposes
generation, lifecycle/configuration state, last full-run time and root conflicts. `forgetCatalog` excludes a row from
matching but keeps its data and root reservation. `deleteCatalog` is generation-bound and requires a separately
validated backup path; the backend backs up the shared SQLite database before deleting the chosen library row and its
cascaded records. Neither Settings removal nor either maintenance operation modifies source files or external exports.
Workers advertise `catalogs.maintenance.v1`; the protocol documents these operations and their required fields.

Workers advertising `database.maintenance.v1` also expose whole-database operations through
`ApplicationServiceOperations::Database` (worker only; no CLI or menu surface): read-only info, integrity/foreign-key
check, statistics and missing-file checks; validated backup; optimize (`ANALYZE`, `PRAGMA optimize`, `VACUUM`);
generation-bound relocation of a moved collection root (`CatalogDatabase::RelinkLibrary`, rejecting overlaps;
Settings are left to the client); generation-bound pruning of removed-row history and unreferenced runs other than the
latest full run (`CatalogDatabase::PruneLibrary`, preview or backup-first run that advances the generation); and
restore from a validated backup after a safety backup of the live database (`CatalogDatabase::RestoreFromBackup`).
Mutating operations are refused while an unfinished catalog job is registered, and backup/restore paths must be outside
the live database and every configured or saved source root. None reads or writes source audio.

Non-paused completions may include bounded, request-local typed diagnostics captured from ordinary error logging and explicit
configuration failures (`RunLogging::SetDiagnosticHandler`, `EmitDiagnostic`, `ReportDiagnostic`).
Expected file-only decode findings remain in the log/report, not in the operation-failure list.
Known blockers supply an affected path and actionable guidance; generic errors retain their actual message without
guessing a cause. Optional fields preserve protocol v1 compatibility; their schema is owned by the public protocol.

Workers advertise `progress.structured.v1` and attach typed snapshots to the existing progress event without changing
v1 or removing informational messages. `RunLogging::ConfigureOperationProgress` resets request-local sequence, stage
instances and weighted estimation; `PhaseProgress` supplies measured counters, phase timing, optional item detail and
final stage states. The public protocol owns fields and fixed stage budgets. Estimates are monotonic and capped below
100% until authoritative request success; elapsed time alone never advances them. Unknown work stays unknown: no
counting pre-pass is added. An unknown-total stage may report a separate monotonic `estimatedFraction` from layout
already being walked (`AlbumCollection.cpp#DiscoveryEstimate`: sibling folders entered under the library root or its
single-folder chain), which advances its weighted budget and a `~` ETA without inventing a total. Nested-stage
heartbeats cannot overwrite a newer active stage. A worker `resume` passes the saved record's completed share to
`ConfigureOperationProgress`, which seeds the estimate with that share of the per-item stage budget; conversion and
repair item stages count earlier verified files through `PhaseProgress::AddResumed` (original total, session-rate
ETA). These are client-neutral observations, not new safety,
transaction, audio or matching policies.

All worker operations are application capabilities independent of any client implementation. The native build,
tests and installation require no client source, graphical environment or JavaScript runtime. The toolkit does not
discover or load frontend modules. `AudioLibraryToolkitCore` is an internal static build target, not an installed
public SDK; the executable's versioned process protocol is the supported integration boundary.

### Run logging

`RunWithArguments` creates one uniquely named session log for the process request, shared by CLI commands and the
interactive menu. The console sink is fixed at `info`: conversion progress/completion, application warnings and errors
remain visible, while per-file successes and expected generated-field normalization are debug-only. FFmpeg warnings
are file-only via `RunLogging::RecordWarning`; linked-FFmpeg errors still reach the console with their known context,
except during `DecodeAnalyzer::Prove` (stage `repair-decode`), whose expected strict-decode errors are file-only and
summarized by one console warning per failed decode because the repair finding or proof reports the outcome.
The file sink
uses config `LogLevel` (0–6) or the CLI `--log-level` override. FFmpeg child-process output is captured without a
shell and logged only to the file with the source path; failed child processes still report their exit error on the
console. Linked-FFmpeg diagnostics are also logged with their known path/stage while
remaining in their existing structured scan records. Unscoped scan diagnostics are logged as unattributed and stay
unattributed in `scan-report.json`. TagLib debug output is routed through the file logger with thread-local file
context. Redirected output suppresses animated progress sequences. Logs older than 30 days and oldest inactive logs
above 1 GiB are pruned; active logs are protected. If log-file creation fails, an explicit console error is emitted
and the request proceeds using console logging only. The session log supplements, and does not replace,
`conversion-audit.json` or `scan-report.json`.
Warning routing does not change diagnostic severity or structured scan capture, including unattributed warnings
and diagnostics from worker threads. File-only warnings respect the file threshold; disabling it does not enable
a per-warning console fallback.
Conversion and repair destination conflicts produce per-library console summaries: output folder, counts,
why execution is blocked and how to resolve it. Full conflicting paths are written only to the session log at
error level via `RunLogging::RecordError`, including when the file threshold is `info`. The console identifies that
log, or explicitly notes that detailed logging is unavailable/disabled. Conversion previews keep skipped-folder
counts on the console and put individual skipped paths at debug level in the session log.
Menu actions log every active source library before preparation, and CLI commands log their source directory or
selected catalog identity. Conversion and catalog transitions identify
the current source library. Startup logs the absolute configuration path and notes that the file can be edited, including for
help/version requests. `RunLogging` serializes transient progress with console log messages so warnings/errors
end the progress line cleanly; transient redraws are not written to session logs or redirected output.
Long phases use `RunLogging::PhaseProgress` (conversion/repair preparation, execution and final verification;
scan discovery, collection, library-wide metadata/decode and publication; duplicate loading, matching, comparison,
reporting and quarantine; database staging, checkpoint and publication): it logs the
phase start, redraws one line every second and whenever track detail changes when interactive, logs a snapshot every
five seconds when redirected, and
logs a final `[done]`/`[stopped]` line with counts, elapsed time and, when the total is known, an ETA. Scan metadata
progress spans every batch of a library rather than restarting per batch. Metadata batches redraw the shared
console progress line, without cursor-up sequences or per-batch completion logs; only the final metadata batch
logs completion. Batch-read details are debug-only, and catalog installation retains its separate result summary.
Conversion execution uses one overall phase across all selected libraries (one library for CLI conversion), counting
audio and companion files only after successful installation. `PhaseProgress::SetDetail` adds the current track's
index, encoding bar/percentage, relative filename, or preparation/audio verification/metadata verification/install
stage; companion copying and final installed-output verification are identified separately. Track encoding reaching
100% is not counted as installation. Transient lines are clipped to the console width at a UTF-8 boundary to avoid
wrapping, with a conservative 80-column fallback. Redirected output retains periodic snapshots and final
`[done]`/`[stopped]` counts, without terminal controls.
Benign tag-key alias normalization (unchanged values) and already-selected tag fixes are file-only warnings via
`RunLogging::RecordWarning`; generated-field normalization remains debug-only. The audit retains every result,
and actionable preservation warnings and errors remain visible.

## Key flows

### Conversion (menu 1/6, `convert`)

1. **Plan** – `FolderConvert::PrepareConversion` resolves input/output, rejects source/output overlap and reserved
   state names, enumerates source entries once, and rejects regular files matching the internal
   `.afc-convert-<pid>-<time>-<n>[.<suffix>]` namespace at any depth (case-insensitive prefix, three numeric identifiers).
   This includes temporary audio, decoder inputs, sidecars, reports and companion copies. Preparation identifies
   the artifact and requests review outside the source tree; it never deletes or silently skips recovery files,
   even with overwrite enabled. Similar filenames without the generated identifier structure remain ordinary input.
   It classifies convertible audio (`MediaTrack::IsFileConvertable`), maps files to
   `<output>/<relative path>` with a unique temporary (`.afc-convert-<pid>-<time>-<n><ext>`), and records existing
   targets and case-insensitive collisions, including file/directory collisions. Both targets count files, audio
   and conversions (FLAC: every convertible file; MP3: `.flac` only) per source subtree. The topmost subtrees with
   audio but no conversions are skipped with all their files and recorded in
   `FolderConversionPlan::skippedDirectories`; a FLAC library without conversions skips its root (`"."`) and writes
   only the report. Every other FLAC directory is retained and every other regular file is copied, including
   unsupported audio beside conversions and folders without audio (K-089). Directory links and non-regular entries
   fail FLAC planning anywhere, including inside skipped subtrees, rather than disappearing from output. MP3 mode
   copies only non-audio companions outside skipped subtrees, converts FLAC and probed lossless sources
   (`IsLosslessAudioCodec`) and applies `ConversionOptions::lossySources` to lossy audio: `Skip` lists it in
   `skippedAudio`; `Copy` (and `Transcode` for sources already MP3) plans it as a companion copy
   (`FolderConversionPlan::lossyCopies`); `Transcode` converts other lossy codecs. It does nothing without a
   conversion or lossy copy. Nothing is written. With MP3 `ConversionOptions::replayGain` track/album, execution
   first measures each source folder's planned sources (album mode also measures up-to-date siblings) in parallel
   with `DecodeAnalyzer::MeasureLoudness` (BS.1770, ReplayGain 2.0 at -18 LUFS); a failed measurement records
   `REPLAYGAIN` failures for that folder's files (K-091). With `ConversionOptions::splitCueSheets` (lossy targets
   only), `.cue` companions are parsed by `CueSheetParser` and matched to one audio file in their folder; each
   matched image is planned as one `PlannedFileConversion` per track carrying a `CueSegment` (start/end, cue-derived
   tags), named `NN - Title`, and its `.cue` is not copied (`FolderConversionPlan::splitImages`). Unreadable, unmatched
   or ambiguous sheets are logged and the image converts whole. `MediaConversionTask` cuts the segment with an
   `atrim` filter (keeping cover art), drops chapters, writes no sidecar, drops whole-image track gain/peak unless
   ReplayGain is computed, replaces the track tags
   (`Mp3TagMetadata::ApplyOverrides`) and verifies TITLE/TRACKNUMBER by readback instead of the whole-image
   preservation comparison. When artwork is resized, the picture audit still runs. ReplayGain slices the
   image measurement per track (peak is the image peak).
   FLAC runs use `Tools.FFmpeg.Flac` for the same planning decisions: `Sources.ExtraFormats` extensions are converted
   only when the probed codec is lossless, `Sources.LossySources: skip` lists lossy audio (including lossy `.m4a`) in
   `skippedAudio`, `Cue: split` plans per-track outputs like the lossy case (named `NN - Title.flac`, `.cue` not
   copied) and `Cue: embed` marks whole-image outputs whose cue text is written to the CUESHEET tag
   (`FolderConvert::PrepareConversion`, `FolderConversionPlan::embeddedCueImages`). The CLI/worker cue flags override
   `Flac.Cue`; the config `Conversion.SplitCueSheets` stays lossy-only.
   Progress is reported per library: `Conversion discovery` (entries visited and convertible audio found; total
   unknown, with a coarse layout estimate and ETA when available) and `Conversion planning` (destinations checked
   out of the known total, with ETA); an early planning failure logs the phase as `[stopped]`.
2. **Preview** (menu only) – `ConvertConfiguredLibraries` plans *all* active libraries, rejects selected source roots
   that overlap, checks cross-library source/output and output/output overlap, prints `ShowConversionPreview`, and
   requires `RUN` (`ConfirmPreview`). Duplicate destinations or existing targets
   without overwrite block the whole run; `FolderConvert::ReportDestinationConflicts` provides the same
   concise diagnostics for the menu and CLI without starting conversion or changing existing outputs.
3. **Execute** – for a plan with audio conversions, `FolderConvert::ExecuteConversion` resolves and preflights the
   encoder before entering or creating the output directory. Missing, incompatible or incapable encoders fail
   without creating an audit, marker or failure folder. Preview and no-encode plans do not launch an encoder.
   It then creates the library folder (ownership = created by this run),
   creates the `.conversion-in-progress` marker directory, then processes audio files sequentially:
   `MediaConversionTask::Run` (convert + verify + audit) then `MediaConversionTask::PostRun` (install). For FLAC,
   announce the source track's parent folder when it changes, before conversion, and indicate the transition to
   copying unchanged files. The folder path identifies root-level tracks and disc subfolders without relying on tags.
   Retained FLAC output directories, including empty ones, are created; skipped folders are logged and never created.
   Unchanged file copies (internally `companions`, including unsupported audio for FLAC) are
   copied to a temporary, verified byte-for-byte (`PreservationAudit::VerifyCopy`) and installed.
4. **Finish** – re-checks every installed file, directory and sidecar (`FlacMetadata::Verify`). The report uses a
   verified temporary and the same output installer. Writes `conversion-audit.json`,
   removes the marker. On failure the report is written, an owned folder is renamed with an error prefix, and the
   marker is retained. A pause writes a `paused` report, keeps the marker and does not rename (K-097).

Preparation distinguishes reserved state in the source from an incomplete-output marker, and reports the full
artifact path. Source-state guidance asks the user to check the selected input and handle artifacts manually;
it never authorizes source changes. An output marker asks the user to wait for any active conversion, choose another
output root (CLI `--output-dir`, menu `OutDirectory`), or inspect and manually archive/remove only the affected library
folder after all conversions stop. Removing just the marker or deleting the whole output root is not recovery.
Overwrite does not bypass the marker, and preparation never moves or deletes partial output.

Per file, `MediaConversionTask::ConvertFile`:

1. probes the source (`FFmpeg::GetFFprobeMetadataAPI`) and rejects it below 16-bit / 44.1 kHz or if required
   properties are unverifiable (`isAtLeastCDQuality`, K-048). AAC bypasses only the bit-depth check because its
   encoded stream does not establish source PCM depth; it still requires a verified rate of at least 44.1 kHz and
   emits a lossy-conversion warning. MP3 also requires a lossless codec (`IsLosslessAudioCodec`; DSD is exempt from the depth check) unless the
   lossy policy is `Transcode`, which skips the depth check for lossy codecs and warns, and mono/stereo unless downmix is enabled;
2. rejects destinations that alias the source or pre-existing temporaries;
3. for MP3 or native FLAC sources (`FlacMetadata::AppliesTo`), writes and verifies a metadata sidecar to a
   temporary when the run's `ConversionOptions::sidecarFormat` is not `None` (K-038); with format `None` it
   only prepares a clean input when appended tags must be removed;
4. runs `ffmpeg` via `runFFmpeg` with `conversionArguments` (K-056). Preparation snapshots `Tools.FFmpeg` into
   the plan's `ConversionOptions`: FLAC rate/depth/compression and MP3 rate/VBR quality have separate typed profiles.
   Each has independent swr/soxr resampler parameters and allowlisted integer encoder options. An explicit runtime
   MP3 quality overrides its profile. Default FLAC remains 16-bit/44100 Hz with triangular dither; MP3 keeps
   44100/48000 Hz and otherwise uses 48000 Hz, with VBR quality 0 and no intermediate FLAC depth reduction.
   The FLAC profile additionally selects, per file, the sample-rate and bit-depth modes, channel downmix/relabel,
   HDCD/de-emphasis/DSD source handling, frame size and resampler (all expressed as filter/encoder arguments in
   `conversionArguments`), then `FlacTagEditor` applies tag-key normalization, encoder-tag removal and ReplayGain
   strip/recompute with TagLib, and artwork resizing, front-cover-only and folder-art embedding run before install.
   `ExistingFlac: copy-matching` copies a FLAC verbatim (then only tag edits apply) when its rate, depth and channels
   already match, no relabel/downmix/HDCD/de-emphasis/cue segment applies and the artwork options are off; every other
   file is encoded. Session overrides (`ConversionOptions::flacOverrides`, from CLI `--flac-set` or worker `flac`)
   are validated by `AppSettingsJson::ApplyFlacOverrides` against the whole `Flac` schema (unknown keys rejected) and
   merged over the configured profile by `PrepareConversion`; the configuration file is never written (K-096).
   Attached pictures are copied per output stream (`-c:v:N copy`); for MP3 with an effective
   `Mp3.MaxArtworkSize` above 0, pictures larger than the limit are scaled to fit (PNG stays PNG, others become
   JPEG at `ArtworkJpegQuality`) (K-125).
   Input/output paths, stream mapping, codec/container identity, tag preservation, overwrite/error handling,
   progress and strict repair decoding stay application-owned, never raw configurable command lines.
   `-progress pipe:1` reports mux-wide
   timestamps through the captured child output. `-stats_enc_post:a:0 pipe:1` with format `afc_audio_time={t}`
   additionally reports actual encoded audio packet timestamps: FFmpeg 7.1 can report mux-wide `out_time_us=N/A`
   for MP3s with attached artwork. `FFmpegProgressOutput` consumes both kinds of protocol records, using audio
   timestamps or valid `out_time_us` and the probed source duration for a clamped, non-decreasing track percentage.
   Measured updates are throttled to once per 250 ms, with a final 100% report at encoder completion.
   Without a verified
   duration, encoding remains indeterminate until it ends. Encoder startup is also indeterminate: a percentage is
   shown only after a real timestamp arrives. Measurements request an immediate interactive redraw, rather than
   waiting for the phase's one-second timer; very short encodes may still finish between FFmpeg's reports.
   Other child output stays in the detailed diagnostic log.
   `MediaConversionTask::SetProgressCallback` passes track progress/stages to the shared phase without changing
   process exit checks, verification or installation;
5. for MP3 output, `Mp3TagMetadata::WriteFromSource` clears FFmpeg's text properties and writes source FLAC comment
   properties into ID3v2.4 using TagLib, avoiding duplicate alias frames. `DESCRIPTION`/`COMMENT` and
   `YEAR`/`DATE` values are combined without deduplication; artwork and chapter frames remain intact. Comments are
   read natively from the FLAC (keeping empty values and order) and pass through `Mp3TagIssues::Resolve` with the
   run's `ConversionOptions::tagIssues` first. Non-FLAC lossless sources use TagLib's unified source properties
   (`Mp3TagMetadata::ReadSourceProperties`, empty values dropped); when TagLib cannot open them, FFmpeg's mapped
   tags are kept. The audit compares the same TagLib source view (K-088). Measured ReplayGain tags replace every
   source `*REPLAYGAIN*`/`R128_*` key, and the audit records the difference as non-fatal `Normalized` (K-091);
6. verifies output codec, configured rate and FLAC depth, preserved channels (explicit MP3 downmix excepted)
   and duration (±0.15 s);
7. verifies the archive again (when written) and runs `PreservationAudit::Compare` (K-029); for MP3, the audit
   reads both ID3 values and tag-key spellings through `Mp3TagMetadata::Read`, rather than mixing that read with
   FFmpeg's flattened dictionary, so repeated mapped values can be verified without a sidecar. Without an archive,
   metadata not represented in verifiable output (for example, FLAC application
   blocks) remains fatal (fail-closed), unless a selected tag-issue resolution explains the difference: then the
   resolved value is recorded as `Normalized` and discarded FLAC-only blocks as non-fatal `SourceOnly`.
   An oversized embedded picture is a non-fatal `Normalized` `picture-payload` entry only if the staged
   candidate fits the artwork limit and its bytes match the independent FFmpeg resize of that source stream (K-125).
   A tag-write failure is recorded as a fatal `NotVerified` tags entry.
   For MP4-family sources, container descriptors (`major_brand`, `minor_version`, `compatible_brands`) and
   FFmpeg's default stream tags (`handler_name=SoundHandler`, `language=und`, `vendor_id=0x0000`) are treated as
   generated metadata rather than user-tag losses.

**MP3 tag issues.** For the MP3 target, `PrepareConversion` runs `Mp3TagIssues::Detect` on each source's native
comments (`PreservationAudit::ReadFlacTagSource`) and records affected files in `FolderConversionPlan::tagIssueFiles`.
Kinds: empty values, numeric genres, embedded NUL, FLAC-only blocks and ReplayGain; empty values and FLAC-only blocks
are ignored when a sidecar is written. `Mp3TagIssues::Choices` lists actions with the recommendation first. The menu
(`ResolveMenuTagIssues`) asks once per kind after the preview and before `RUN`; `TagIssueResolution: "auto"` takes
the recommendations. CLI `ask` fails in `ConvertAudioFolderToOutput` before writing, logging the file list to the
session log. `ApplyTagIssueResolutions` stores choices in `plan.options.tagIssues`, removes `SkipFiles` audio and the
companions of the topmost folder left without audio. Resolutions apply only to output tags; sources are unchanged.

**Sidecar policy.** `MetadataSidecarSettings::Resolve` turns the configured `MetadataSidecars` policy for the target
(`ConvertToFlac` / `ConvertToMp3`) and the run's disable request into the effective format: `disabled` (default) → none;
`optional` → `Format` unless the menu prompt answers NO or the CLI passes `--no-metadata-sidecar`; `required` →
`Format`, and a CLI disable request is a configuration error. `Format` is `binary`, `json` or `both`; `both` writes
the `.flac-metadata` and `.flac-metadata.json` sidecars together, installing, verifying and rolling them back as a set,
and `--update` treats the output as current only when both exist and verify. A per-run choice
(`--metadata-sidecar none|binary|json|both`,
worker `metadataSidecar`) overrides the policy and `Format` for that run only, except that `none` is rejected
when the policy is `required`; it is recorded in the job invocation but never written to the configuration
(K-124). Menu option 1 and CLI `convert` resolve it
before planning; scan, duplicates and DB import never write sidecars. `conversion-audit.json` is always written and
records the effective `metadataSidecars` value.

`MediaConversionTask::InstallTemporaryOutput` installs the sidecar first (backing up an existing one when
overwriting), then the audio; on audio failure it restores or removes the sidecar and leaves the temporary in place
(K-041).

### Metadata repair (menu 4, `repair`)

`AudioRepair::Prepare` recursively inspects `.flac` and `.mp3` files with `RepairRules::AnalyzeSelected`,
which delegates to `RepairRules::Analyze` for the default metadata-only selection. `RepairRules::Catalog` lists
the rule IDs; `--rules` narrows the selection. The default rule set retains MP3 ID3v1 for older
players; the CLI `--remove-id3v1`, explicit `--rules mp3.redundant-id3v1`, or the per-run menu prompt opts in to its
removal when redundant. Each rule yields findings that
are either automatically fixable or review-only. **In default metadata mode**, fixes only rewrite metadata: an edit is
`head + source[audioOffset, audioOffset + audioSize) + tail`, so the audio/frame range is copied byte-for-byte and
never decoded. A tag is removed only when it is empty, a byte-identical duplicate, or fully redundant with another
tag; anything else that differs is reported for review rather than guessed. "Redundant" means every mapped value
is present without losing a track/disc total, and every embedded picture matches in type, description and image
bytes. Numeric ID3v1 genres are not equated with text genres, comment frames with language/descriptors are not
assumed equivalent, and unknown or read-only APE fields are retained for review.

| Rule | Fix |
|---|---|
| `flac.leading-id3`, `flac.trailing-tags` | Remove ID3v2 before `fLaC`, or ID3v1/APE after the frames, when every value is already in the Vorbis comments; otherwise review |
| `flac.multiple-comment-blocks` | Remove an extra VORBIS_COMMENT block only when every comment repeats the first block and both vendor strings match; otherwise review |
| `flac.duplicate-comments`, `flac.empty-comments` | Remove exact duplicate (case-insensitive key, identical value) or valid empty comments; malformed comments are retained for review, and conflicting or semicolon-joined CDTOC is review-only |
| `flac.picture-descriptor` | Correct PICTURE MIME from image magic bytes, and width/height/depth/colors from the PNG/JPEG/GIF header (libFLAC conventions); image data unchanged |
| `flac.invalid-seektable` | Replace an invalid SEEKTABLE with same-size PADDING |
| `flac.invalid-comments`, `flac.missing-md5` | Review only |
| `mp3.duplicate-id3v2` | Remove a repeated leading ID3v2 tag when redundant with the first |
| `mp3.duplicate-frames`, `mp3.empty-frames` | Remove repeated standard text frames only after the other selected edits, and remove empty plain text frames except the tag's only frame; other frame types and flagged frames are retained |
| `mp3.text-encoding` | Rewrite valid ID3v2.3 text, TXXX, COMM and USLT frames using v2.4-only encodings (UTF-16BE/UTF-8) as UTF-16 with BOM; malformed fields are review-only |
| `mp3.picture-mime` | Correct APIC MIME from image magic bytes |
| `mp3.redundant-id3v1`, `mp3.ape-lyrics3` | Remove redundant ID3v1 (opt-in) or APE when every value is in ID3v2; otherwise review; Lyrics3 is review-only |
| `mp3.stream-garbage`, `mp3.unsupported-id3-layout` | Review only |

ID3v2 tags with unsupported versions, flags or layouts are reported without modification. Duplicate leading tags are
not removed when CHAP/CTOC offsets may depend on their positions. Rewritten ID3v2 tags keep their original size
(padding absorbs shrinkage); when combined edits do not fit, those edits are rolled back for review so MP3 audio and
absolute chapter offsets do not move. Duplicate-frame checks run after encoding normalization to avoid creating new
duplicates.
Existing FLAC padding is retained and expanded, or a new padding block is added when possible, to absorb shrinkage
of the FLAC metadata section. Unreadable files are reported as `unreadable`.
By default FLAC frame integrity is not checked: unrecognized bytes after the last frame can be treated as part of the audio
range and missed, even though strict conversion rejects them. `no-repairs-needed` means no detected metadata-rule
findings, not a verified audio stream.
CLI and worker repair may optionally narrow inspection using exact finding codes from an active committed SQLite
catalog library whose recorded source root is the repair input. Catalog generation is captured in the job invocation
and checked on resume. The selected files still undergo the ordinary fresh repair analysis; catalog findings are
neither repair proof nor authorization. Reports label this partial scope and explicitly state that unselected files
were not inspected.

Workers with `repair.paths.v1` also accept `repairPaths`: source-relative FLAC/MP3 file or album paths.
This cannot be combined with catalog candidates. Empty, unsafe, missing, unsupported, duplicate or fully excluded
selections fail rather than broadening inspection. `AudioRepair::Prepare` still validates the source tree and applies
fresh analysis and normal proof rules only to selected audio. Companion files in affected folders are copied unchanged,
not inspected or repaired. JSON/HTML label `selected-paths` scope; the saved invocation preserves it on resume.

**Optional integrity path.** `RepairIntegrity::Categories` is resolved once per request from built-ins, optional
`RepairCategories` config and per-member CLI/menu/worker overrides. Metadata defaults to `fix`, integrity/container/decode
to `off`. `detect` never contributes an edit. Structural parsing is independent of strict full decoding.
`RepairRules::AnalyzeSelected` keeps the legacy metadata path, and dispatches native frame walks to `ScanFlac` or
`ScanMp3`. New IDs must never enter metadata defaults via the old empty-set-means-all convention. Container checks
identify content; a file suffix or a tag signature alone never authorizes a writer.

The run-only `--recover-flac` / worker `recoverFlac` / menu `RECOVERY` choice enables additional bounded FLAC
recovery under integrity `detect` or `fix`. It is not a config default and is recorded in the job invocation for
resume. A complete CRC and continuity walk can corroborate an incorrect block bound or a single constant
channel count/precision; metadata recovery can move a unique initial-run STREAMINFO, correct an overstated
Vorbis count from complete entries, or shorten a comment block to its counted entries followed by terminal
padding. All ranges stay outside compressed frames. Unknown envelopes, missing STREAMINFO, format transitions,
invalid blocks and ambiguous boundaries remain review-only. Legacy sample-offset numbering is recognized only
with variable block evidence, a complete CRC walk and matching original sample count; AVIF-brand recognition
does not authorize an artwork descriptor rewrite.

FLAC parsing consumes header, subframes, residual partitions, alignment and CRC footer from the known frame start;
it never locates the last frame by scanning backwards for nonzero bytes. The repairable suffix is a bounded fill
region *outside* a fully parsed program, not any zero run. Frame CRC, numbering, discontinuities, unknown tags and
partial frames cannot be repaired by rewriting checksums or discarding samples. Reconcile only supported, unambiguous
STREAMINFO fields and seek targets. Layer III lengths, protected CRCs and reservoir references, Xing/Info/LAME and
VBRI are inspected without rewriting MP3 frames: even a count-only edit can affect gapless presentation. The
`mp3.leading-data` and `mp3.trailing-data` rules are the narrow exception: only bytes outside a fully corroborated
frame run and recognized external tags can be removed. Prefix removal is refused when the first frame carries
Xing/Info/VBRI because player gapless behavior may depend on it. CRC, VBR counts/tables, mid-stream loss of sync,
truncated frames and parameter changes remain diagnostic-only.

An eligible stream edit is an ordered map of source byte ranges; comparison reconstructs the plan and verifies
replacement bytes, **all unchanged bytes**, exact output length and frame structure. The original source SHA-256
binds preview evidence to execution. `DecodeAnalyzer::Prove` supplies strict PCM evidence separately from scan reports.
When inspection already strictly decoded a repair candidate, `PlannedFile::decodedDigest` binds that decode to the
source SHA-256 (recorded only if size and modification time were unchanged across analysis); execution re-checks the
digest, reuses the decode for re-analysis and, for FLAC, as the source proof instead of decoding the source again. A
digest mismatch fails the file. MP3 proofs always decode the source again because they use a different frame offset.
Every stream edit requires strict decode of the held staged file, checking sample count, precision and the original
nonzero FLAC MD5 (signed little-endian interleaved original-width PCM); absent a stored digest, both complete files
must decode strictly with matching sample interpretation, count and SHA-256. A digest computed during repair cannot
authorize a suffix trim from a failing original. The ordinary strict-source-failure exceptions are independently proven FLAC
suffix fill with original nonzero MD5 and declared count matching all retained frames, or an MP3 edge cut whose
rejected packet is attributed to the exact removed range and whose already-decoded PCM hash/sample count matches the
complete strict output. A packet can also contain a valid frame: the frame boundary, not the packet start, determines
what is removed. Opt-in FLAC recovery can additionally use the original sample count and nonzero PCM MD5 to
authenticate strict staged PCM after a bitstream failure or independently bounded invalid metadata envelope.
The frame sequence must be complete and unchanged; a failed witness does not publish the staged file.
An unattributed I/O or setup failure is not authority for recovery. There is no
re-encoding, concealment, remuxing or repair of compressed samples.

Default category selections retain JSON schema 2. Non-default runs use [repair report schema 3](../docs/schemas/repair-report-v3.schema.json):
effective modes, per-finding category and source-relative byte evidence, strict decode results, and per-file edit
ranges and proof, including partial source PCM evidence when strict decoding fails at a packet intersecting a proposed
MP3 edge edit. A successful proof does not imply publication; only installed and verified files get `appliedRules`.
Both HTML views distinguish changing file bytes from changing decoded audio. The worker advertises optional category
support separately from its v1 `repair` operation. The existing output tree, parallelism and failure policy below apply to both paths.
Repair preparation announces its source before discovery and reports discovery, inspection and planning progress,
including elapsed time while work is pending. Discovery/planning totals are unknown; inspection shows completed
files and a percentage once discovery establishes the total. Execution progress counts only verified installed
files, including unchanged companions, not merely staged files. Progress is per library and per phase; phases with
a known total add a rough ETA from the phase's average rate after five seconds. Interactive progress updates one line every second; redirected output
receives periodic five-second snapshots instead. Phase boundaries are logged in both modes. Preparation remains read-only.
After preparation, menu option 4 shows finding counts by rule and saves one searchable HTML preview per library
in the system temporary directory, validated to be outside every active source library. Preview reports identify
proposed per-track edits and unresolved findings; they are retained on cancellation. If the preview cannot be saved
safely, repair does not start. The menu defaults to Inspect only, which runs configured checks in detect mode and
stops after reporting. Choose Create repaired copies and type `RUN` to authorize writing to `repaired-metadata`;
CLI `repair --dry-run` still prints JSON.

Output is a separate `repaired-metadata/<library-name>` tree. In the menu, a library's repair output may not overlap another active
library's source or another library's repair output (for example, two libraries with the same `mediaName`); either
fails before any repair is installed. Only folders containing a safe repair are copied, each with its
subfolders (a nested repaired folder is copied once, as part of its nearest repaired ancestor); every regular
file in those folders is retained, and unrelated files are copied byte-for-byte. The changed FLAC is written to a
unique temporary, then verified (`RepairRules::Verify`) against the plan: exact size, head and tail bytes equal to
the planned edit, audio range byte-identical to the source, and re-analysis finds no remaining fixable defect. Execute
re-analyzes each source first and fails if its fixes no longer match the preview. Only verified output is installed;
repair code writes only to the separate output tree; source files are read-only to repair operations. Inspection and
verified staging use bounded parallel workers (four by default;
CLI `--jobs` accepts 1–16); installation and report updates are ordered, and after the first failure uninstalled
staged files are cleaned up. Existing destinations fail unless overwrite is enabled. CLI `--dry-run` prints a complete
schema-2 JSON report with `status: dry-run` and `plannedRules`, without creating repair output; usual session logs
still apply. A retained `.repair-in-progress` marker from an unfinished or failed run blocks preparation even with
overwrite; the error names the marker and the user must inspect, move or remove it, unless the run resumes the job
that owns that output (K-097). An in-progress marker and
``repair-report.json` (schema 2) records execution state, enabled rules, findings with rule/count/status and separate
risk label, unchanged-risk and fix-risk descriptions. Per-file rules are named `plannedRules` until successfully
installed, then `appliedRules`; installation status and audio/metadata impact are also recorded. After the JSON report is installed, `AudioRepair::Execute`
writes an offline `repair-summary.html` from the same execution state, including on partial failure when report
writing is possible. Both the preview and summary present the same findings in two views. "Issues by severity"
groups findings by issue (rule, with review-only findings as a separate issue), ordered High (needs review), Medium
(compatibility caution), Low; each issue states once the risk of leaving it unchanged and of applying the fix, then
lists affected album folders (marked as all or some of the folder's inspected tracks) and their tracks, linking other
issues on the same track. "Albums by severity" lists only folders with findings, highest severity first (failed, then incomplete,
folders first within a severity), with affected/total track counts, the issues present, tracks with multiple issues, and each track's issues and
changes. Planned or unapplied changes are worded as proposals; only verified, installed repairs claim unchanged audio.
The HTML preview uses the same risk descriptions
for planned fixes. Both execution report names are reserved at the output root and follow the normal overwrite
policy. A summary write failure is reported without discarding the JSON report or installed files. The
CLI returns non-zero when there are findings requiring manual review or when an operation fails.

Repair preparation rejects a source root or any discovered source entry that is a symlink or reparse point,
including regular-file links. Repair output remains separate from the source; staging uses held directory handles
and no-follow file creation, then verifies before publication. Output directory chains are revalidated before
staging, installation and report writes. Windows holds directory handles without delete sharing; removal of a marker
reopens it for deletion and checks that its directory identity is unchanged. Windows publication uses the anchored, checked output path and verifies
the installed file identity. Before staged content verification, Windows closes the flushed writer and reopens
the same regular file under a read-only handle that excludes writes and deletion. Identity and size must survive
that transition; its finalized last-write time becomes the publication baseline, avoiding false change alarms
when closing a writer updates timestamps on network storage. Publication still checks identity, size and timestamp,
and installed content is verified again. Identity-query failures and mismatched fields are reported distinctly.
A successful run with no repairs needed still publishes JSON and HTML reports without copying audio.
A separate same-permission process deliberately moving directories between checks can
still race ordinary filesystem operations.

### Catalog extraction and optional exports (menu 2, `catalog`)

`ScanFolderAndCreateJSON`: discover albums (including files directly under the library root) in batches of
`AlbumsSplitThreshold` (`AlbumCollection::LoadAlbumsCo`). Preparation fails if the source root or any discovered
entry is a symlink or reparse point, including regular-file links; the scan does not follow or silently omit links.
Discovery also does not descend below `RecursionDirectorySearchDepth`; each depth-limited folder is logged, counted
in the menu preview and recorded as a `scan_depth_limit_skipped` warning with `affectedPath` in `scan-report.json`.
The scan report also lists each traversed regular file excluded by `CatalogExtensions`, with its source-relative path,
lowercase extension, exclusion reason, and best-effort size. The inventory does not include files in depth-limited
folders and does not imply a metadata/decode attempt.
One bounded-depth recursive walk collects both folders and accepted audio files; it avoids a separate full-tree
folder pass followed by per-folder enumeration. Discovery then
reuses prior SQLite records for unchanged `(path, size, full-precision mtime)`
when incremental cataloging is enabled (a quick rescan; a deep rescan via `--deep`/`--full-rescan` rereads every file),
and recomputes album-level findings from current tracks. `AlbumCollection::ImportMetadata` marks reused tracks
(`MediaTrack::catalogRecordReused`); after a committed, non-replayed publication, `runCatalog` logs and emits a
`CatalogRescanSummary` (reused/read tracks and `CatalogImportResult::filesRemoved`) that the worker reports as
`completed.catalogSummaries`.
It then reads remaining accepted formats from `CatalogExtensions` with `TagLibReader`, and container chapters through
the linked FFmpeg libraries
(`AlbumCollection::ImportMetadata`). When asynchronous metadata reads are enabled, a bounded worker pool is reused
across albums within each metadata batch, and each track's requested integrity or analysis decode starts after its
metadata read completes; decode concurrency is independently limited by `DecodeWorkers`. With asynchronous reads
disabled, metadata remains serial and requested decodes use their bounded worker pool. The scan then sorts by normalized album artist and publishes the complete in-memory records to SQLite in a single library
transaction. The primary catalog operation does not require JSON or archive exports. When JSON is selected,
schema-v2 records are written to `catalog-json/library-<identity-digest>/` and a `scan-manifest.json` inventories
the complete export batch set, byte sizes and SHA-256 digests. Native FLAC archives are separate run-scoped outputs
under `catalog-archives/library-<identity-digest>/<run-id>/`, each with its own manifest; they are not owned by the
JSON export manifest. Archive export defaults to off (`ScanFlacMetadataArchives=none`). Its format is `binary` (byte-exact
`.flac-metadata`, restorable), `json` (readable `.flac-metadata.json` from the same extracted structure) or `both`;
the menu asks per run (NONE/BINARY/READABLE/BOTH, because JSON toggles the catalog JSON export), and CLI
`--archive-format`/`--store archive` and worker `archiveFlacMetadata` override the configured default. CLI and worker
runs that do not specify a format write no archive. Successful catalog runs retain earlier run-scoped archive
outputs. JSON and archive exports install independently after SQLite publication; an export failure does not roll
back the committed catalog and the run-scoped report records `sqliteCommitted: true`. Database rows and unrelated
files remain untouched by export replacement.
JSON export batches carry the manifest scan ID. Any operation consuming an export validates the manifest's exact
batch set and hashes before using records; prototype JSON-import and JSON-directory duplicate routes are not supported.
Records keep normalized multi-value tags separate
from source-scoped raw tag entries and include technical properties, picture descriptors, and explicit
support/analysis statuses; chapter boundaries and chapter tags come from libavformat. Native FLAC archives contain the
original marker, metadata blocks, and recognized leading/trailing tags but no audio frames. When archiving is enabled,
other formats remain decoded catalog inventories only and are counted as unsupported in the manifest and scan
diagnostics; when disabled, no archive is attempted; the JSON manifest records that its archive policy is disabled.
FFmpeg format and stream tags are retained with `ffmpeg.format` and `ffmpeg.stream.<index>` scopes; they are not
added to normalized tags a second time. Old incremental records without the current metadata-inventory version
are reread.
Tag validation records missing title/artist/album tags, malformed track/disc numbers, non-ISO dates, malformed
MusicBrainz UUIDs, ISRCs and EAN/UPC/GTIN check digits, and album-level inconsistencies for album, album artist,
release date, and label. Album validation also flags duplicate/gapped per-disc track numbers and inconsistent or
mismatched declared track/disc totals without treating the folder as proof of album completeness.
Unavailable properties are omitted, including unknown FLAC STREAMINFO sample counts and MD5 signatures.
An inaccessible discovered directory, an output write/close error, or an accepted audio track with a read/JSON error or
without usable sample-rate/channel data fails the scan before installation, preserving the prior generated JSON
(K-035). Catalog error policy: with `--continue-on-error`/worker `continueOnError`, an unreadable accepted track is
instead removed from the publication and recorded in the database table `catalog_failures` (created on demand; path,
stage, code, message, run, first/last failure and attempts per track); its previous record and its album are kept,
the readable tracks are committed, and the run ends `failed` (exit 1, `catalog-tracks-failed`). A later run of the
collection that reads the track clears its row (`CatalogDatabase::ReadFailures`, worker `catalogFailures`). With
`--max-errors N` an active job pauses (`error-limit`) once N tracks failed in the session and publishes nothing.
Inaccessible directories and output errors still fail the run. TagLib reads use a read-only stream. The menu preview discovers albums without reading track metadata and
reuses the discovered batches. A scan preview preflight or discovery failure may write a diagnostic report in a safe
system temporary directory before confirmation, but never installs a catalog. `profile` selects `standard` (default),
`verify`, or `analyze`; the profile maps to metadata-only, full-decode integrity, or decode plus signal-analysis work.
Integrity and analysis tiers decode the audio once, report decode/sample/hash results, and
analysis adds per-channel signal statistics and zero-padded-hi-res findings. Decode failures are retained in the
record without discarding successfully read tags. Each run writes `scan-report.json` under `catalog-reports/library-<identity-digest>/<run-id>/` with run status, duration, structured diagnostics,
and distinct discovered, serialized, staged, and installed counts. Discovery counts advance as accepted tracks are
encountered and can be partial on discovery failure. Filesystem exceptions include their affected path and native
error code and category when supplied; accepted audio paths are also linked as track paths. Library-level diagnostics
omit `albumPath`. FFmpeg warnings/errors without a thread-local
file capture are recorded at scan scope, never guessed to belong to a track. Record-level non-fatal diagnostics
remain in the corresponding catalog record; a failed extraction writes the report separately without publishing partial SQLite rows. The report contract is
`docs/schemas/scan-report-v3.schema.json`. Version 3 adds the per-file skipped inventory; version 2 omits `albumPath`
for library-level diagnostics and version 1 remains available for older reports. `Tools.FFmpeg.Analysis` configures the silence threshold
and true-peak measurement. Cached analysis is reused only when these settings match the recorded measurement
indicators; older records lacking them are reanalyzed. Turning off true peak retains sample-peak and integrity work.
`AlbumsSplitThreshold` limits metadata batches. `JsonBatchTargetBytes` defaults to 0 (disabled); when positive,
staged JSON files never exceed the limit, including array and fragment wrappers. Albums that do not fit are serialized
as indexed, scan-set-identified, single-track fragments. If a track and its required envelope cannot fit, the scan
fails without installing staged output. Incremental cache loading validates the manifest's batch inventory and hashes,
then reassembles and validates complete fragment sets; missing, altered,
duplicate, inconsistent or mixed batches/fragments are rejected before use. With the limit enabled, the writer buffers
at most one fitting album or one track fragment at a time; with it disabled, it streams the album wrapper and one
track record at a time. Preflight
and report-write failures attempt a separate report under the system temporary directory, outside all source
libraries, with its path logged. If the temporary location is unsafe or unavailable, the error remains log-only.

### Duplicates (menu 3, `duplicates`)

The interactive menu reads `CatalogDatabase::ListLibraries` and offers only libraries with a committed full run,
matching stable `LibraryId`, and an unchanged configured root. It loads the selected library IDs through
`CatalogDatabase::ReadAlbums` and matches those records in memory. The album read verifies the selected root and
generation within the same SQLite read transaction; a publication or relink between selection and reading requires
reselection rather than mixing inventory with newer albums. Catalogs with changed roots, incomplete runs, or
no configured library are shown as unavailable. The menu duplicate path does not depend on JSON files.
A selected committed library with zero current albums is valid input: matching succeeds with no candidates or
groups (and an empty report when requested). An empty selection, unknown ID, missing commit or unreadable catalog
still fails.
The menu preview shows the effective duplicate policy without editing or saving it. For a confirmed quarantine
copy, the backend holds the job registry's catalog reservation lock across catalog generation verification,
fresh source checks and the verified copy. A running, paused or interrupted catalog job for a selected
library refuses the copy with the job ID. Read-only matching does not acquire the copy lease. New catalog
reservations may have to retry while any copy holds the registry lock; existing unrelated jobs can continue.

CLI `catalogs` and worker `listCatalogs` use `ListSharedCatalogs` to serialize SQLite inventory as JSON lines.
Records use stable library IDs and a generation-based content key. They never discover, parse, or delete export
folders, and do not rescan audio. Configured libraries without a committed catalog appear as not scanned; forgotten
libraries remain visible with a forgotten status but are excluded from matching. The Desktop saved-collection manager
shows saved rows that are no longer configured and makes explicit that Settings removal retains both records and the
root reservation.

`ForgetCatalog` and `DeleteCatalog` require the selected library ID and generation. Permanent deletion first creates
and validates a non-overlapping SQLite backup, then deletes the library in a generation-checked transaction with
foreign-key cascades. The root is released only after deletion succeeds. Catalog preflight names both overlapping
roots so a retained database entry can be identified even when it is no longer configured.

Worker `duplicates` accepts one or more committed `libraryIds`; optional JSON exports are not matching inputs.
Inventory does not delete export folders.

`ProcessCatalogDuplicateAlbums`: consume records read from one consistent SQLite snapshot, reassemble fragments,
then call `DuplicateMatcher::FindDuplicates` (pure in-memory; no I/O or settings lookup). CLI, worker and menu
preflight rejects any selected overlapping library roots before reading the snapshots; it never silently drops
records from an overlap. The in-memory matcher retains alias handling for direct callers. Per-album track
pairing uses a deterministic augmenting-path bipartite matcher: it maximizes matched-track cardinality before
searching alternatives in preference order (MD5, unique track number, unique title, closer compatible durations).
Albums whose
canonical folder path repeats (overlapping libraries) are aliases: only the first is compared, and a content difference
is warned. Alias content is compared per track by file name and full catalog record (or legacy size and probe data);
the library-relative path is ignored because overlapping roots record the same file differently. Candidate pairs come from indexes on normalized album name (UTF-8 case/accent/punctuation folding, NFC/NFD
equal, optional edition-text stripping), MusicBrainz release ID, stored FLAC MD5 (buckets above 64 albums skipped and
warned) and, with fuzzy names, artist; each unordered pair is evaluated once (`EvaluatePair`). The album name is the
most common track tag (folder name fallback). Tracks pair by MD5, unique disc/track number, unique title, then closest
duration within `max(DuplicateDurationToleranceSeconds, SizeMatchPercentageThreshold% of the longer)`; unknown
durations pair in order. Equal track counts with all tracks paired are required unless `DuplicatePartialMatches`.
Confidence: exact (all pairs by MD5), strong (MusicBrainz match, or name and artists match with known durations and no
MusicBrainz conflict), probable, partial. Differing artists reject unless MusicBrainz or MD5 agree. Album artist and
track artist sets are compared. Accepted pairs are grouped by union-find. The flow re-probes each grouped album once,
with parallel reads of scanned paths, then prints `DuplicateComparison::DescribePair` output in deterministic
duration/title/path order. Each pair starts with a prominent confidence banner that marks the active rule-based label
and shows exact/strong/probable as ordered tiers, with partial identified separately as coverage-only; the one-line
candidate log also uppercases the label. All coloured labels reset inherited styling and use normal-intensity black
text, avoiding terminals that render bold black as grey. ANSI background colour is used only for interactive stdout that supports it,
and is disabled by `NO_COLOR`; redirected logs retain the plain-text banner. This label is not a probability. Every
readable matched track shows filenames, titles, disc/track tags, match method,
stored-hash agreement, current duration/delta/tolerance, file bytes, codec, sample rate, declared bit depth, channels,
layout and reported bitrate. Known technical differences are listed; unknowns are not counted as equal.
Current container and first-audio-stream tags are compared separately; equal values are counted, differing/missing
values printed in full, with UTF-8-safe wrapping and escaped control characters. Artwork/video streams are not
mistaken for audio; additional audio streams are explicitly warned.
`DuplicateComparison::DescribeAlbum` provides a group recap adjacent to review: menu-aligned album numbers,
current release/artist/date/edition/label/catalog/identifier tag variants, track counts, format/resolution variants,
duration/bytes over readable scanned tracks, and scan-only artwork/integrity/findings inventories.
In the console recap, other immediate files/folders are listed as uncompared companions; no recursive or non-audio content comparison is
implied, even though a whole-folder quarantine copy includes them.
The recap repeats each direct pair's confidence, rationale, coverage and hash agreement without repeating track
details. Exact confidence means every pair has equal recorded PCM SHA-256 or declared FLAC MD5 (K-119), not
byte-identical files or fresh decoded-audio verification at match time.
Properties are not source-quality scores; no automatic keep/delete recommendation or signal-quality analysis is made.
Missing tracks retain their positions;
new immediate files are reported but not substituted. For v2 records, changed size or available modification time
is reported and retained in the snapshot; recap warnings flag changed/missing/added files and advise rescanning.
These attributes cannot prove file identity; legacy records lack this check and candidate selection still reflects
the scan. Hashes, artwork descriptors and integrity/findings remain explicitly scan-only, never reverified claims.
The presentation module performs no I/O and changes neither matching nor quarantine policy. Probe errors fail the operation.
The CLI operation remains noninteractive and read-only; folders are opened only with `--open`.
`duplicates --report <file>` writes a [schema-1 JSON report](../docs/schemas/duplicate-report-v1.schema.json)
(status, statistics, aliases, groups, pairs with confidence, evidence, track pairings and unmatched tracks) via a
sibling `.partial` and atomic no-overwrite publication; an
existing report or a path inside any source library is refused. Report generation fails for legacy input without a
trusted library root, and a failed or stopped run still records its status.
Current reports also carry a descriptive top-level `context` (creation time, matcher settings and, per compared
library, its source root, the committed snapshot it read (run ID, commit time, extraction profile and generation
verified by `CatalogDatabase::ReadAlbums`) plus album, track, albums-in-groups and group counts), built in
`ProcessCatalogDuplicateAlbums` and written by `writeDuplicateReport`. It is optional for readers,
absent in older reports, and never authorizes changing source albums.
Groups optionally carry `albumDetails`, serialized by `DuplicateComparison::AlbumDetailsJson` from the same
read-only re-probes used for console comparison. Report generation additionally inventories every nested directory
without following links, using album-relative entry names/types/sizes/available modification times.
Non-audio regular files carry freshly read SHA-256 for companion-content comparison. Inspection/hash errors fail
the operation rather than claiming a complete snapshot. Scanned track paths retain readable/changed/missing status.
`current` contains probe-time file size, duration, container, first-audio properties/count and separately scoped
container/audio tags; `scan` is the original v2 catalog record, or null for legacy input. Pictures, native tag
frames/encodings, hashes, integrity and findings in `scan` remain scan-time evidence, not fresh verification.
Added immediate audio remains an unprobed folder entry. Optional `recursive: true` and `nestedTracks` distinguish
full inventories from older immediate-only reports. Nested CD/bonus audio is probed with bounded metadata workers
without extra signal analysis; its `scan` is null. It is comparison-only, not added to candidate matching, confidence,
or source-write authorization. Consumers may align nested tracks by relative path only when labelled as such, never as
matcher evidence. Console-only runs do not perform this extra recursive inspection.
Stopped/failed reports may contain details only for albums already probed. Older reports omit the optional field.
Menu option 3 rejects overlapping selected libraries before reading their catalog rows, then opens only the current
group's folders and calls
`DuplicateReview::ReviewGroup` after the group's pairs: Enter/`CONTINUE` advances, `STOP` or EOF ends review, and an
album number selects that whole album folder for quarantine while more than one album remains. The group displays
its direct-match edges; a proposed selection is rejected if the remaining induced graph would disconnect. The preview
shows exact paths and requires `COPY`; any other confirmation cancels. Afterwards the group list is shown again with
quarantined albums marked; later pairs involving a quarantined folder or its descendants are skipped.
The summary distinguishes user-stopped review and counts completed comparisons, quarantined albums, and skipped pairs.

Source libraries are read-only, so all duplicate quarantine is copy-only: the toolkit never modifies, renames or deletes
the original album; the user deletes reviewed originals if desired. Worker requests that include the retired
`duplicateSelectionAction` field are rejected. Copies use a unique
`OutDirectory/quarantine/album-<time>-<sequence>/<original-folder-name>` destination, with a sibling `move.json`
receipt (historical name). They copy regular files and directory structure (including artwork and empty/nested
folders), restore file modification times on the copy, verify the complete inventory and each file byte-for-byte
(`PreservationAudit::VerifyCopy`), and recheck source identity and inventory. No destination is overwritten.
Receipts progress through `copying` and `completed`. Interrupted/failed copies are retained for inspection rather
than silently retried or erased.
Library roots/ancestors, albums outside configured active libraries, identical/aliased/nested pair folders, links and
reparse points inside an album, and output roots overlapping any configured source library are refused. Configured
paths are used for I/O and canonical paths only for safety comparisons; output publication uses a
`ScopedCurrentDirectory` anchor. Folder opening is explicit: type `OPEN` during interactive group review or use the CLI `--open` flag.
Scan JSON, manifests, archives, and SQLite are not rewritten; scan again after review
to refresh the catalog.

### Shared SQLite catalog (menu 2, `catalog`)

The menu, CLI, and worker `catalog` operation use `ScanFolderAndCreateJSON` as their extraction engine and publish
complete in-memory records through `CatalogDatabase::Import` before installing optional exports. The default is
SQLite only. `catalog-json/library-<identity-digest>` contains optional JSON batches; per-run FLAC archives and
reports use `catalog-archives/library-<identity-digest>/<run-id>` and `catalog-reports/library-<identity-digest>/<run-id>`.
An export error does not roll back SQLite; reports distinguish this case with `sqliteCommitted: true` and `status: failed`.
Report staging closes its writer before installation. Windows output installation retries sharing/lock violations
and access-denied errors (also returned when replacing a file opened without delete sharing), with six attempts
and five exponential waits totalling 1.55 seconds. A persistent failure remains an error; retries never delete the
destination or relax the overwrite policy.
Each library uses a `catalog` job with its own checkpoint journal. Resuming it runs extraction through SQLite publication
and rejects a changed job fingerprint. Other selected libraries that did not start are not part of that job.
Recovery streams CRC-validated scan journal objects directly into the metadata cache in append order, so the latest
usable entry replaces earlier sessions without retaining and reparsing a second serialized-record map. Invalid newer
records evict older cached versions and are reread. Legacy batch checkpoints are still read and validated first,
with their records moved instead of copied. SQLite-cache and job-record restoration report record counts during
`scan.preparation`; the fresh source inventory and per-track reuse checks are unchanged.
A catalog job reserves its physical source and the canonical database/library ID pair through running, paused and
interrupted states in the local job registry. A second run must first resume or dismiss the holder.

`CatalogConfiguredLibraries` previews all selected libraries, then runs the same catalog workflow as the CLI and
worker. The menu defaults to SQLite only and offers independent JSON and native FLAC archive exports. The interactive
duplicate menu reads this shared database. The default database is `catalog.sqlite` in the versioned per-user
configuration directory; `Catalog.DatabasePath` can select another supported local-storage path, while
`Catalog.StorageKind=network` refuses the live database.

The catalog menu defaults to active sources; `LIBRARIES` can select other configured roots for the current run
without changing their configured active state. It offers Standard, Verify and Analyze, mapped to the metadata-only,
integrity and signal-analysis scan tiers. Incremental menu cataloging loads current records from committed SQLite runs,
not from the JSON export.
Every record includes G1 identity, G2 technical properties, G3 normalized tags and G5 structure for duplicate
matching. Standard also selects G4 raw tags and G6 findings; Verify adds G7 integrity; Analyze adds G7 and G8 signal
measurements. Per-run overrides can change only those optional groups, and G8 requires G7. `extractionGroups` records
actual coverage in each media record; cache reuse requires a superset of the groups selected for the new run.
Discovery counts accepted audio and skipped regular files separately by lowercase extension in the preview and
scan report. This inventory covers only traversed directories and does not imply a tag or decode attempt on skipped files.
The catalog menu also estimates cache-reusable tracks and metadata rereads using the same cache predicate as extraction;
Verify and Analyze previews additionally estimate decode candidates and compressed input bytes. Estimates are explicitly
preliminary because source files may change or become unreadable after preview.
Native FLAC pictures and ID3 attached pictures include SHA-256 of the embedded image payload in JSON and SQLite.
Linked artwork is not fetched or hashed. Image bytes are not stored in the catalog.
The database lookup matches the stable library ID, canonical root and extraction fingerprint (reader revision,
probe budgets and signal-analysis settings); the metadata reader then checks tier, selected-group coverage, size
and full-precision mtime.

The database uses schema version 3 and stable configured library GUIDs. Roots are mutable attributes, not identity;
each successful full-library run is published in a transaction and updates the library's committed-run status.
A normal publication cannot change the root of a registered ID. After changing the configured path, explicitly
confirm `RELINK` in Manage catalogs. Relink rejects overlapping roots and verifies current relative paths, sizes,
full-precision modification times, and available file SHA-256 values. It updates the root, root history, album paths
and generation in one transaction without rewriting file identities or touching audio.
Publication rejects registering an overlapping root under another ID unless the worker `catalog` request explicitly
uses feature `catalog.replace.v1`. `listCatalogs` includes configured-only rows with their configured `libraryId`,
generation `0`, and backend-resolved conflicts, so clients can identify saved overlap IDs and generations before
asking for approval. `replaceCatalogs` must exactly name every overlapping saved collection and its current generation;
the backend rechecks the full conflict set and generations in the publication transaction. It requires a validated
pre-publication backup outside every source root and the live database. It respects folder exclusions and rereads
every included file rather than reusing records from replaced IDs; clients require `catalog.replace-scoped.v1`
when exclusions are present. Approved saved collections are deleted in the
same transaction that publishes the new collection, so any publication failure restores all old rows. Their Settings
entries and enabled flags are not changed. Parent scans can replace multiple child collections; a nested scan replaces
the entire saved parent collection, including rows outside the new nested root or in excluded folders. Selected roots still cannot overlap
one another; replacing any overlapping saved collection still requires explicit approval. A
replacement job persists its approval set and backup path; another unfinished catalog job for any replaced ID blocks
the operation. Replaying a committed replacement requires its original validated backup containing every approved
old collection generation. A missing backup is never recreated from the post-replacement database.
Optional JSON/archive exports still run after SQLite publication, so their failure does not undo a
committed replacement.
Menu and `catalog` publication compare
the generation observed before extraction with the live generation inside the write transaction; a changed catalog
requires a new run. A `catalog` job persists its original baseline and uses its job ID as the SQLite run ID:
replaying the same committed run does not republish rows or increment the generation. A newer generation
prevents replay of the old publication. Reports and FLAC archive directories use the same run ID; recovery
checks for changed extraction records and validates any existing archive before reusing it.
Only a completed catalog run can reconcile absences, and only within its included area. CLI and worker requests catalog the source directly;
they do not import JSON exports. A currently reachable, listable source root is required. An unreadable or
unreachable root fails closed. An unseen file is soft-removed only after checking for filesystem absence; unseen
paths still on disk are retained as excluded and are not used in current matching. Before menu publication, the user sees the number of currently cataloged files that
would be removed; removals over 20% of currently present files or over 500 files require typing `REMOVE` after the
ordinary `RUN` confirmation. CLI `catalog --allow-mass-removal` and worker `catalog` with
`allowMassRemoval: true` explicitly authorize the same threshold. `CatalogDatabase::Import` recalculates
current-file and removal counts inside its `BEGIN IMMEDIATE` transaction and rolls back an unapproved mass removal.
A worker run with root-relative folder exclusions leaves all rows under those subtrees unchanged, without probing
their saved paths. Scoped publication upgrades v3 to v4 in the publication transaction and records the exclusions
in `catalog_runs.excluded_folders`; it advances generation without changing the last full run. The first partial
run can create a usable catalog with no recorded full scan. Scoped scan JSON lives in a run-specific folder under
`catalog-reports/<library>/partial/`; optional FLAC archives and reports retain their run IDs and record the exclusions.
Older workers cannot open a v4 database.
`CatalogDatabase::ListLibraries` exposes status and counts; `ReadAlbums` filters by stable library ID. JSON export
remains an optional catalog artifact and can be regenerated from a committed snapshot without reopening source audio.

Manage catalogs separates catalog status and counts, configuration membership, source availability, current job,
and artifact presence. Presence is not validation. Validate checks the schema definitions, schema and enum
documentation, integrity, foreign keys, record/run associations and selected committed records and counts without
rereading source audio. It verifies present JSON exports against their producing committed run and library,
including complete batch inventory, hashes, record schemas and fragments. A valid older export is labelled
older rather than corrupt; absent optional exports are not errors. It verifies the latest run's native archive
manifest and hashes and can regenerate a manifest-backed JSON export from a read snapshot under
`catalog-json-reexports/library-<id>/`, after confirmation. This does not reopen audio or replace scan-time
exports and native archives. Scan-time manifests use their scan ID as the catalog run ID; re-exports carry a
separate `producingCatalogRunId`. Re-exports without that association cannot be verified against the catalog.
`BACKUP` previews and creates a verified standalone SQLite snapshot and SHA-256 manifest under
`OutDirectory/catalog-backups`, on local storage outside the sources. It does not restore or prune backups,
or include audio and external artifacts.
`FORGET` changes an active library's lifecycle state
without deleting rows or exports; matching and incremental reuse exclude it until a new run commits. The update
requires the generation displayed to the user to still be current.

SQLite uses WAL with `synchronous=FULL`; imports update the live database under a transaction rather than replacing
the whole file or manually deleting journal sidecars (K-111). Unsupported or network storage is refused before live
catalog writes. Schema documentation and interpretation guidance remain queryable from the database.
Per-run scan reports distinguish the SQLite commit (`sqliteCommitted`) from JSON and native archive
publication (`catalogJsonOutcome`, `catalogArchiveOutcome`). Missing reports after interruption do not imply
that a sink succeeded or failed. These are report artifacts, not an additional SQLite run-attempt history.

### Operation-based output layout

`OutputLayout` appends the operation category and library identity to the configured `OutDirectory` or CLI
`--output-dir` base root. It is shared by menu and CLI conversion, scan, repair and quarantine.
The category names and artifact locations are listed in Files and schemas. Library naming and relative source paths
are unchanged; lower-level conversion and repair APIs still accept an exact library destination.

Optional scan-time JSON exports use `catalog-json/library-<identity-digest>`; duplicate matching reads committed
SQLite snapshots and does not consume JSON batches. Manage catalogs can separately regenerate an export from a
committed snapshot under `catalog-json-reexports/library-<id>`. Scan staging paths remain independent of the
published operation category.

Conversion, repair and quarantine outputs are independent of catalog publication. Cataloging updates the shared
per-user SQLite catalog (or the configured local `Catalog.DatabasePath`) transactionally, then installs selected
JSON and archive exports independently; export failures do not roll back committed rows. Source-safety checks,
output overwrite policy and quarantine confirmation remain unchanged.

### Output-directory anchoring

`PlatformUtils::ScopedCurrentDirectory` validates that an output root does not overlap its source before creating or
installing files. For Windows targets shorter than `MAX_PATH - 64`, it enters the output directory so renames cannot
redirect the active operation. Near-limit and longer Windows paths use an ancestor shorter than `MAX_PATH - 64` and
open each directory from that anchor with delete-sharing disabled. They validate the opened directories' resolved
paths and expose absolute extended paths through `ResolvePath`; filesystem paths receive the `\\?\` prefix at the
Windows directory path limit (`MAX_PATH - 12`). Scan preview and incremental-cache I/O also use extended prefixes on
shorter output directories because generated archive filenames can push their full paths beyond `MAX_PATH`.
For mapped drives, validation canonicalizes the deepest existing output ancestor and derives missing descendants from
that stable path; it does not canonicalize a not-yet-created extended-path descendant. Existing components are still
resolved individually, and each directory is checked after entry/open so reparse-point redirects remain rejected.
Conversion, repair, scan installation, and catalog publication use these resolved
paths and check `IsAnchored` before finalizing. Windows working-directory changes and restoration use ordinary
drive/UNC paths, not the extended prefix: legacy FFmpeg launchers such as Chocolatey's .NET shim reject an inherited
`\\?\` working directory. File I/O retains extended-path support. `Restore` releases the directory locks before an
owned failed conversion folder is renamed, preserving the ownership and marker behavior in K-097.
`tests/scoped_current_directory.cpp` checks long-path anchoring and rename denial; generated conversion, scan, and
database integration fixtures cover the corresponding output paths.

## Contracts and invariants

- **Sources are read-only to application operations.** Every planned write target must be outside the source tree;
  overlap and source links are rejected during preparation. Output operations revalidate directories and use
  anchored or handle-relative I/O as supported by each platform. A separate same-permission process deliberately
  moving directories between checks remains an unavoidable race; no cross-platform filesystem API provides a
  transaction against that adversary.
- **Install only after success.** Output is written to a unique temporary, verified and audited, then moved into place
  (`installFile`: `MoveFileExW` on Windows; rename or hard-link/copy elsewhere). Repair output follows the same
  temporary/verification/install rule. Without overwrite an existing target is never replaced (K-041). Update mode
  (`--update`, worker `update`, or the menu's `UPDATE` answer when existing outputs block a run) trusts only a
  completed schema-v2 conversion audit matching the source/output roots and target, the effective profile fingerprint,
  and per-file source/output snapshots. Resume may also trust the paused audit belonging to its validated job marker.
  Matching outputs remain untouched; changed snapshots are rebuilt through the
  same temporary/verify/install path. An absent or untrusted manifest, including outputs created under a different
  profile, requires an explicit run-wide `rebuild` or `keep` choice (`--unverified-output` in CLI,
  `unverifiedOutputPolicy` in worker requests). Kept-unverified outputs are not made trusted by that choice. Source
  snapshots are rechecked before audio or companion installation. Update reports but never deletes outputs without a
  source. Snapshots compare size and modification time, not file contents; edits preserving both are not detected.
- **Configured paths for I/O, canonical paths for safety checks only** (K-032). Known exception:
  `ConvertConfiguredLibraries` validates each library with `fs::is_directory` on its canonical path.
- **Stops at the first error by default**; earlier outputs remain; no batch rollback (K-024). With
  `ContinueOnError`/`--continue-on-error`/worker `continueOnError`, a failed audio file or companion copy is recorded
  (`status: failed`, per-file `errorType`) and the remaining files are converted; the run ends
  `completed-with-errors` (exit 1, marker removed, folder not renamed). Structural, I/O and unexpected errors still
  abort. `--max-errors N`/worker `maxErrors` (requires continue mode) pauses a job run with `pauseReason: error-limit`
  once N files failed in the session (without a job the run stops); resume retries them. Menu runs continue with the next library and report Partially completed.
- **Folder playlists (opt-in):** `Conversion.Playlists`/`--playlists`/worker `playlists` adds a `PlannedPlaylist`
  per output folder with audio (`<folder>.m3u8`, entries relative and sorted). Planned after companions so a copied
  source playlist of the same name wins; written last from the destinations that did not fail
  (`playlistText`), through `writeTextOutput` verify-then-install; tag-issue skips prune its tracks.
- **Ownership:** only library folders created by the current execution are renamed on failure; a pause renames
  nothing (K-097).
- **Reserved names:** `conversion-audit.json` and `.conversion-in-progress` at a library root; a source containing
  either name in any letter case blocks the run on every platform; an existing in-progress marker in the output
  blocks reuse.
- **FLAC completeness:** every written folder is complete: each enumerated regular file outside a skipped subtree is
  converted or copied, and each directory outside it is retained. Skipped subtrees (audio, no conversions) are
  omitted entirely and listed in the report. Unsupported filesystem entries or filename collisions fail rather than
  being silently omitted.
  Any source file or directory symlink/reparse point, including links inside a subtree that would otherwise be
  skipped, fails conversion preparation; links are neither followed nor materialized as file contents. Plans are
  preview-time snapshots, not transactional filesystem snapshots; unrelated existing output files are not deleted.
- **External FFmpeg tools are child processes with argument vectors**, never shell commands (K-056).
  Catalog scans and duplicate-report re-probes use TagLib and linked FFmpeg libraries; the ffprobe executable is not
  used for metadata extraction.
- **Counts reflect confirmed work only** (installed files, installed JSON batches, committed DB batches, processed
  duplicate pairs) (K-024).

## Configuration

`AppSettingsJson::LoadForCommandLine` selects an explicit `--config` or the versioned per-user `config.json`.
An unversioned prototype configuration is detected only to print a notice; it is never read, changed or migrated
(K-110). The working, executable and old shared directories are not searched for active settings.
`--config` must name an existing file.
`PlatformUtils::UserConfigDirectory` selects `%LOCALAPPDATA%/AudioLibraryToolkit/v1` on Windows,
`$XDG_CONFIG_HOME/AudioLibraryToolkit/v1` (or `~/.config/AudioLibraryToolkit/v1`) on Linux, and
`~/Library/Application Support/AudioLibraryToolkit/v1` on macOS. The previous unversioned prototype config is
reported if present but is never read, changed or migrated. When the per-user file is missing, an operational run
uses `AppSettingsJson::CreateInitialConfiguration`: if stdin and stdout are terminals, it prompts for an output
directory and an existing input library, resolving entered paths to absolute paths before saving; without a terminal
or when input ends before setup is complete, it writes an empty template and exits
with editing instructions. The new file starts from the commented `config.default.json` template found by
`AppSettingsJson::FindDefaultConfigTemplate` beside the executable (staged by the build) or in
`<exe>/../share/AudioLibraryToolkit` (installed by `cmake --install`). Setup answers replace only the template's
empty `OutDirectory` and `MediaDirectoryList` values, preserving comments, and the result is re-parsed. A missing
template, one that fails validation or contains preset paths, or a failed fill falls back, with a warning, to JSON
generated from built-in defaults. Creation is exclusive and never overwrites an existing file. Help/version requests do not
create a file. Both menu and CLI overlay a found file on built-in defaults via `AppSettingsJson::LoadWithDefaults`.
Windows setup reads console paths as UTF-16 and converts them to UTF-8 before validation and storage.
Defaults contain no libraries or output path. The menu rejects an incomplete existing file; CLI operations take
their explicit input and require `OutDirectory` or `--output-dir`, except duplicate reporting, which needs no output
root. Existing incomplete files are not changed automatically.

`Version` identifies the on-disk configuration format, not the executable or worker protocol.
`AppSettingsJson::UpgradeConfiguration` compares the raw JSONC object (not the defaults-overlaid read snapshot)
with the installed template. Check constructs and validates the candidate without writing. Explicit migration
adds missing object members, preserves arrays and existing values, carries `UseAsyncFFmpegCalls` into
`UseAsyncMetadataReads` if needed, and installs the new version and changes together using the revision-checked
config save and `.bak` recovery copy. Additive migrations accept unversioned files and earlier numeric
`major.minor.patch` versions with the same major; the current template can also complete
a partially populated current-version file. Version `1.2.0` relocates legacy flat fields into functional groups,
migrates the encoder alias to `Tools.FFmpeg.Executable`, and removes the unused quality-metrics key.
Legacy flat files remain loadable without automatic rewriting; grouped values take precedence when both exist.
Unknown versions, duplicate keys, incompatible types and mismatched or
missing templates are errors, never grounds for first-run fallback. A complete current file is not rewritten.
Every change to `config.default.json` requires a higher `Version`, matching built-in defaults, and migration
coverage for the previously shipped version. A rename or type change needs an explicit rule, not a guessed
conversion. `tools/check_config_version.py --base <revision>` checks the version bump on pull requests and pushes to main.
`MediaDirectoryList` entries must be objects; `isActive` must be boolean and `mediaPath` a string when present; an
active entry requires a non-empty `mediaPath` (an empty path would resolve to the working directory). Violations
fail configuration loading.

The template and worker snapshots use the following groups. Leaf names below are relative to their group.
`Version` remains top-level. Unknown fields survive migration and partial patches.

| Group / keys | Default | Used by |
|---|---|---|
| `Library.OutDirectory`, `Library.MediaDirectoryList` | empty root / list | Output root and named active/inactive sources; runtime output overrides do not save configuration |
| `Scan.Incremental`, `Scan.ScanTier` | true, `catalog` | Cache reuse; catalog tags/properties, integrity full decode, analysis additional signal measurements |
| `Scan.CatalogExtensions`, `Scan.ScanFlacMetadataArchives` | `.flac`/`.mp3`, none | Scan formats and optional original FLAC metadata exports; independent of conversion sidecars |
| `Scan.RecursionDirectorySearchDepth` | 10 | Folders deeper than this (root children = 1) are neither cataloged nor traversed |
| `Scan.AlbumsSplitThreshold`, `Scan.JsonBatchTargetBytes` | 2000, 0 | Album-count batch limit and optional hard JSON byte limit; oversized albums split into track fragments |
| `Conversion.MetadataSidecars` | binary; both targets disabled | Sidecar format and per-target disabled/optional/required policy |
| `Conversion.TagIssueResolution` | `ask` | MP3 tag prompts/fail-closed behavior; `auto` applies recommendations |
| `Conversion.ParallelJobs` | 0 | Concurrent audio encodes, 0-16; 0 = hardware concurrency capped at 8 (fallback 4); clamped to the audio count |
| `Conversion.ContinueOnError` | false | Record a failed file and convert the rest instead of stopping |
| `Conversion.Playlists` | false | Write `<folder>.m3u8` in each output folder receiving audio |
| `Conversion.LossySources` | skip | MP3 handling of lossy sources: `skip`, `copy` unchanged, or `transcode` (MP3 sources copied) |
| `Conversion.ReplayGain` | off | MP3 ReplayGain tags measured from the source: `off` (copy source tags), `track`, or `album` (per source folder) |
| `Conversion.SplitCueSheets` | false | Lossy targets: cut a single-file album with a matching `.cue` into tagged `NN - Title` tracks |
| `Conversion.Presets` | `portable-mp3`, `phone-opus`, `apple-aac` | Named conversion bundles (`Target` plus optional `Mp3Quality`, `BitrateKbps`, `MaxArtworkSize`, `DownmixToStereo`, `ReplayGain`, `LossySources`); `--preset`/worker `preset` fills only unset run options; a file's object replaces the defaults as a whole |
| `Repair.RepairCategories` | metadata fix; other categories off | Independent category defaults; runtime overrides are not persisted |
| `Duplicates` | existing matching defaults | All seven duration, naming and partial-match settings; legacy size-percentage name still means duration |
| `Performance.UseAsyncMetadataReads` | true | Parallel TagLib reads; old async alias accepted |
| `Performance.MetadataScanMaxThreads`, `Performance.DecodeWorkers` | 0, 0 | Automatic metadata cap / independent full-decode cap (at most 4 and half hardware concurrency) |
| `Logging.LogLevel` | 1 (0-6) | Detailed session-file threshold; CLI overrides, console remains concise |
| `Tools.FFmpeg.Executable` | `bundled` | App-relative encoder or explicit absolute override; never PATH lookup |
| `Tools.FFmpeg.Flac`, `Tools.FFmpeg.Mp3` | separate profiles above | Typed format, resampler and allowlisted encoder tuning; output verified against effective profile |
| `Tools.FFmpeg.Flac` policies (1.11.0) | fixed 16-bit/44.1 kHz, `keep` channels, `reencode`, lossy `copy`, `Cue: keep`, tags/artwork unchanged | Sample-rate/bit-depth modes, channel downmix and layout, frame size, `ExistingFlac`, `Sources.*` (extra formats, lossy policy, HDCD, de-emphasis, DSD), `Tags.*`, `Cue`, `Artwork.*`; see F-007. Seek tables and padding are not configurable (FFmpeg's muxer always writes the MD5 and an 8 KiB padding block). CLI `--flac-set` / worker `flac` override them for one run |
| `Tools.FFmpeg.Mp3.MaxArtworkSize`, `ArtworkJpegQuality` | 0, 2 | Scale MP3 pictures larger than N px to fit (0 keeps originals; 64-8192); JPEG `-q:v` 1-31 for resized artwork; `--max-artwork-size`/worker `maxArtworkSize` override per run (K-125) |
| `Tools.FFmpeg.Probe` | 10485760 bytes / 5000000 microseconds | Linked-library metadata probe budget; does not relax strict repair decoding |
| `Tools.FFmpeg.Analysis` | true peak on / -60 dBFS | Optional inter-sample true peak and decoded leading/trailing silence threshold |

Configuration patches recursively merge objects and replace lists/scalars. `ExtraEncoderOptions` is an intentional
whole-map replacement: `{}` clears prior tuning rather than inheriting old options. Legacy flat patches are routed
into the existing group. Removed legacy argument strings are not runtime overrides.
| `MediaDirectoryList[]` | empty | Menu requires at least one active `{ LibraryId, isActive, mediaPath, mediaName }`; `LibraryId` must be a unique GUID; a non-empty `mediaName` must be a single directory name (missing or empty names use the source folder name); active entries require a non-empty `mediaPath` |
| `Catalog.DatabasePath`, `Catalog.StorageKind` | empty, `auto` | Empty path selects the per-user shared catalog; storage kind rejects network or unclassified storage unless explicitly classified local |

`DatabaseFileName`, `resultPath` and `dbPath` are not used for output naming.

## Files and schemas

| Artefact | Location | Writer |
|---|---|---|
| Converted audio | `<root>/normalized-flac\|converted-mp3/<name>/<relative path>.flac\|.mp3` | `MediaConversionTask` |
| Metadata sidecar | `<audio file>.flac-metadata` (binary) or `<audio file>.flac-metadata.json` (MP3 and native-FLAC sources, per `MetadataSidecars`) | `FlacMetadata::Save` |
| Unchanged file copies | Same relative path; non-converted regular files (FLAC) or non-audio companions (MP3), outside skipped subtrees | `FolderConvert::ExecuteConversion` |
| Audit report | `<library output>/conversion-audit.json` | `writeAudit` in `FolderConvert.cpp` |
| Session log | `%LOCALAPPDATA%\AudioLibraryToolkit\logs\afc-<timestamp>_<pid>_<sequence>.log` (Windows); XDG/HOME state directory elsewhere | `RunLogging::Start` / `RunLogging::Finish` |
| In-progress marker | `<library output>/.conversion-in-progress/` (directory) | `FolderConvert::ExecuteConversion` |
| Job state | Registry: `%LOCALAPPDATA%\AudioLibraryToolkit\jobs\<id>\job.json` (Windows), `$XDG_STATE_HOME/AudioLibraryToolkit/jobs/<id>/` (else `~/.local/state/...`), or `AUDIOLIBRARYTOOLKIT_STATE_DIR`. Convert/repair: `run.json` (job identity), CRC-protected append-only `journal.jsonl` and `lock` inside the output's `.conversion-in-progress` / `.repair-in-progress` marker, removed before the marker on completion. Catalog: journal, lock and extraction checkpoints in the registry directory. Job records retain output-relative `failedItems` and `retryItems` identities for exact failed-target retry and recovery | `Jobs::JobRun`, `Jobs::Journal`, `Jobs::JournalDirectory` |
| Repair reports | `repaired-metadata/<library>/repair-report.json` (default schema 2; non-default categories schema 3) and `repair-summary.html` alongside it | `AudioRepair::Execute` |
| Album JSON | Optional `OutDirectory/catalog-json/library-<identity-digest>/media_out_<name>[_<n>].json` (schema v2; includes selected `extractionGroups`; see `docs/schemas/media-catalog-v2.schema.json`) | `AlbumCollection::SaveAlbumsToJSON` |
| JSON export manifest | Optional `OutDirectory/catalog-json/library-<identity-digest>/scan-manifest.json` (schema v1; JSON batch inventory and SHA-256 integrity) | `writeScanManifest` |
| Catalog run report | `OutDirectory/catalog-reports/library-<identity-digest>/<run-id>/scan-report.json` (schema v2; SQLite commit and export outcomes) | `installScanReport` |
| FLAC metadata archive | Optional `OutDirectory/catalog-archives/library-<identity-digest>/<run-id>/` (native metadata blocks and a separate manifest; no audio frames) | `FlacMetadata::Save` / `FlacMetadata::Verify` |
| Quarantined duplicate album | `OutDirectory/quarantine/album-<time>-<sequence>/<original-folder-name>/` plus sibling `move.json` | `DuplicateReview::ReviewGroup` after explicit `COPY` confirmation (source unchanged) |
| JSON diagnostic reports | `<album json>_ffmpeg_error.json` when captured (excluded from inputs); legacy `_error.json` reports are also excluded | `AlbumCollection` |
| SQLite catalog | `<versioned user config directory>/catalog.sqlite` by default; `Catalog.DatabasePath` override (`user_version=3`) | `CatalogDatabase::Import` |

**Sidecar:** original leading ID3, `fLaC` marker and every metadata block byte-for-byte, plus trailing APE/ID3v1;
no audio. Describes the source, not the output.

**`conversion-audit.json` (`schemaVersion` 2):** `source`, `output`, `target` (`FLAC`/`MP3`/`Opus`/`AAC`),
`profileFingerprint`, `metadataSidecars`, `status`
(`completed`/`completed-with-errors`/`paused`/`failed`), `errorType` (`""`, `AUDIO`, `PRESERVATION`, `COPY`, `IO`,
`INCOMPLETE`), `updateMode`, `continueOnError`, `parallelJobs`, `playlists`, `counts`
{`plannedAudio`, `plannedCompanions`, `installedAudio`, `installedCompanions`, `skippedAudio`,
`plannedDirectories`, `skippedUnchangedDirectories`, `failed`, `upToDateAudio`, `upToDateCompanions`,
`unverifiedOutputs`, `keptUnverifiedOutputs`, `profileMismatches`, `orphanOutputs`,
`plannedPlaylists`, `installedPlaylists`, `upToDatePlaylists`},
`unverifiedOutputPolicy` when explicitly chosen, `unverifiedOutputs[]`, `profileMismatches[]`, and
`orphanOutputs[]` (relative output paths), `upToDate[]` (relative sources kept in update mode),
`skippedUnchangedDirectories[]` {`source` (relative
directory, `"."` for root), `files`, `audioFiles`}, `skippedAudio[]`, MP3 only: `counts.skippedByTagIssue`,
`tagIssueResolutions` {issue key → chosen action label}, `skippedByTagIssue[]` (relative sources), `lossySources`, `replayGain`, `splitCueSheets`, `maxArtworkSize` (0 = original artwork),
`counts.splitCueImages`, `counts.copiedLossyAudio`, `copiedLossyAudio[]` (relative lossy sources copied as companions),
FLAC only: `splitCueSheets`, `embedCueSheets`, `counts.embeddedCueSheets`, `replayGain` (when recomputed) and
`flacOverrides` (the validated session override object, when one was supplied),
`files[]` {`source`, `output` (relative), `kind` (`audio`/`companion`), `errorType`? (failed files), `status`
(`not-attempted`/`failed`/`audited`/`installed`), `metadataArchive`? (the first sidecar), `metadataArchives`? (every
sidecar path, present only when `metadataSidecars` is `both`), `preservationChecked`, `preservationPassed`,
`resources[]` {`status`, `resource`, `name`, `detail`, `fatal`}, and trusted update records' source/output size and
modification-time snapshots plus associated cue-sheet snapshot when applicable}. Resource statuses are
`PreservationAudit::Status`: `Preserved`, `Normalized`, `SidecarOnly`, `MissingOrChanged`, `NotVerified`, `SourceOnly`.
`companion`/`*Companions` denote unchanged file copies and include unsupported audio for FLAC; MP3 still skips
other audio. `plannedDirectories` is zero for MP3; `skippedUnchangedDirectories` applies to both targets. Skipped
folders are planning results; they are listed even when the run later fails.

**Album JSON v2:** array of `{ "Album Path", "Library Root", "Folder", "Tracks": [MediaRecord] }`. Each `MediaRecord` separates
filesystem identity, available technical properties, normalized tag arrays, raw scoped tags, picture descriptors,
reader support, validation findings, and analysis status. It does not archive embedded picture bytes or claim complete native-block
inventory; `support.nativeInventory` is `partial` for FLAC/MP3. The scan accepts the configured `CatalogExtensions`
case-insensitively (default `.flac` and `.mp3`); TagLib properties are also available for explicitly enabled M4A/MP4,
Ogg/Opus, WavPack/APE, WAV and AIFF files. The scan rejects the whole batch if an accepted track cannot be serialized
as usable audio metadata.

**SQLite catalog schema v3/v4:** normalized `libraries`, `albums`, `files`, `tags`, `raw_tags`, `pictures`, `chapters`,
`chapter_tags`, `measurements` and `findings` tables, with `v_tracks`, `v_findings` and `v_albums` views.
`files.record_json` preserves the complete schema-v2 record; file identity is `(library_id, relative_path)`, where
`library_id` is the stable configured library GUID.
`schema_docs`, `enum_docs` and `catalog_meta` provide queryable descriptions, units, examples and AI interpretation hints.
`CatalogDatabase::ListLibraries` reads library identity and the latest full run directly from `libraries` and
`catalog_runs`, including for existing v3 catalogs whose `library_status` view does not project the run ID.
Inventory remains read-only and does not recreate views or migrate the catalog.

## Threading and process lifetime

- Conversion: preparation, companion copies, directory creation, audit writes and the final verification run on the
  calling thread. Audio encodes run on `BoundedTaskRunner::ForEach` with the resolved `ParallelJobs` workers, each
  owning one synchronous FFmpeg child (`CreateProcessW` / `fork`+`execv`+`waitpid`) and its own temporaries; audit
  records, progress and album-folder logging are serialized by a mutex. Child launches are serialized and inherit only
  their own standard handles (Windows `PROC_THREAD_ATTRIBUTE_HANDLE_LIST`; POSIX `FD_CLOEXEC` pipes), so a sibling
  never holds another worker's pipe open or, on Windows, locks its temporary files. In stop mode the first failure stops claiming new files.
  Encoder preflight runs bounded identity/capability probes (10 seconds and 2 MiB output per probe).
- Metadata import: when enabled, `BoundedTaskRunner::ForEach` runs a bounded per-album set of worker threads that
  claim track indexes from an atomic counter.
  At most `min(valid tracks in album, effective worker cap)` workers run; `MetadataScanMaxThreads=0` selects hardware
  concurrency (fallback 4). Workers finish before the next album is processed, and exceptions are rethrown after joining.
  `UseAsyncMetadataReads=false` keeps TagLib scan reads sequential.
- Decode stage (`integrity`/`analysis` tiers): a separate bounded `BoundedTaskRunner` pass after the album's TagLib
  reads, capped by `DecodeWorkers` (0 = 1 worker on single-core hosts, else `min(4, hardware_concurrency/2)`).
  Decode failures are recorded in the record without discarding tags (`AlbumCollection::ImportMetadata`).
- Duplicate comparison: each grouped album's track re-probes run through `BoundedTaskRunner::ForEach`, capped by
  `MetadataScanMaxThreads` (0 = hardware concurrency, fallback 4), and finish before the comparison is used;
  re-probes use libav and are not bounded by `DecodeWorkers`.
- `FFmpeg::ffmpeg_log_callback` is process-wide and appends to a mutex-protected buffer.
- `AppSettingsJson::AppSetting` is a lazily created process-wide instance read from worker threads; initialise it
  before starting tasks.
- No daemon or background process outlives the command; a crash leaves the marker and temporaries for inspection,
  and its job becomes `interrupted` (lock not held) and resumable.
- Persistent jobs (F-014, K-097): workers poll `Jobs::PauseController` before claiming the next item (album scope
  also waits for the current album/folder), so active items finish and are journaled before the run returns exit
  code 3. While a job is active, Ctrl+C escalates album → item → immediate exit; worker control lines are read by the
  worker's stdin thread and request the same pause. `CheckOutputResources` requests an item pause when the output
  is unreachable or has less than 1 GiB free. Journal appends are serialized; `job.json` and `run.json` are replaced
  atomically. A new convert/repair run reserves its marker exclusively before taking the job lock inside it; a resume
  checks the marker's `run.json` identity, takes the lock, and only then discards abandoned temporaries. A failed
  conversion closes the journal and lock before renaming its owned folder (open handles block the rename on Windows).
  Scan jobs are registered before discovery. The combined directory and track inventory walk polls the pause
  controller between filesystem entries; a scan stopped there has no partial catalog and resumes by rebuilding the inventory.
  Metadata/decode claims, including reuse of cached records, also poll independently of `AlbumsSplitThreshold`:
  album scope finishes the active album, item scope starts no further reads, decodes or cache reuse. Each completed
  track at the requested tier is journaled before its progress event; resume overlays those records on batch checkpoints,
  validates their source fingerprints and tiers, and reuses them without publishing a partial catalog. Published JSON
  batching remains unchanged. Resume progress uses the original operation's stage weights.
  Catalog job fingerprints include FFmpeg probe and analysis settings, not encoder settings. Older catalog
  jobs can upgrade the fingerprint after their original settings are verified; an incompatible job must
  restore its settings or be dismissed before a new run can claim its reservation.
  Fingerprints exclude parallelism and the error policy (`jobs`, `continueOnError`, `maxErrors`), so `resumeJob` can
  override them for one session (`--jobs`; worker `continueOnError`/`maxErrors` for convert and catalog jobs)
  without `acceptChanges`; the saved invocation is not rewritten.
  Job discovery derives status from the registry and ownership lock. Gracefully paused/failed sessions do not
  replay per-track journals just to list jobs, check reservations or dismiss them. Suspect detection replays
  history only for an interrupted job with at least two sessions; actual resume still validates and replays
  the journal when restoring installed outputs or catalog records.
  Journal reopening separates an unterminated crash tail before appending the new session. Failure to persist initial
  registry/session state refuses media work; later journal/registry write failures log an error and request a safe stop
  (`job-state-write-failed`). Appends flush to the OS, not necessarily through a device's write cache.
  Resume keeps journaled installs whose output still matches and redoes the item active at the stop; items active
  during two consecutive abnormal stops become `suspects` that `--skip-suspect` sets aside. On Windows
  `ScopedJobActivity` keeps the system awake. Repair registers its job before discovery/inspection so preparation can
  pause; if destination preflight prevents execution, the unused job and marker are discarded. Conversion resume
  verifies required metadata sidecars against the source before keeping a journaled destination. Failed conversion
  records retain failed output-relative target identities; retry is restricted to that set and forces replacement,
  and a paused retry persists its original restriction.
- Worker mode reserves stdout for protocol events and redirects application console logs to stderr. The
  stdin reader is untied from application stdout while controls run concurrently with console capture; pause acceptance
  and application of the request share the completion lock so a late control cannot pause the next operation.
  On Windows the worker uses a Job Object with kill-on-close; on POSIX it runs in a process group so client cancellation can terminate
  the worker and its FFmpeg descendants. Completed verified outputs are not rolled back.

## Error handling

Functions return `0`/`true` for success and log with spdlog; exceptions are caught at flow boundaries
(`RunWithArguments`, `RunLegacyMenu`, `FolderConvert::ExecuteConversion`) and turned into failure codes.
`PreservationAudit` uses an internal `ParseError` exception converted to `NotVerified`/fatal entries. A failed
conversion records its class in `MediaConversionTask::GetFailureType`.

## Platform boundaries

Portable core with narrow conditional blocks (K-006). Windows-specific code: `wmain`, console code pages,
`PlatformUtils::UserConfigDirectory`, `PlatformUtils::WindowsLongPath`, `ScopedCurrentDirectory`'s long-path fallback (short working-directory anchor and
directory handles opened without delete sharing), `FFmpegRuntime::QuoteWindowsArgument` + `CreateProcessW`, `MoveFileExW`,
`CompareStringOrdinal`, SQLite `win32-longpath` VFS (K-042). POSIX branches:
`fork`/`execv`, rename/hard-link install, `sqlite3_open`. `JsonUtils::tryParseMember` uses the portable
`JsonUtils::caseInsensitiveEquals` helper for case-insensitive keys (K-033).

## Build and external dependencies

CMake is the shared project build (`CMakeLists.txt`, `AudioLibraryToolkit/CMakeLists.txt`), with Ninja presets for native
Windows and Linux Debug/Release builds (`CMakePresets.json`). `AudioLibraryToolkitCore` owns the shared implementation and
links the SQLite amalgamation, CLI11, header-only spdlog and FFmpeg; `AudioLibraryToolkit` owns the executable entry point.
Windows x64 and Ubuntu 24.04 x86_64 use the platform-specific shared SDKs in `cmake/ffmpeg-lock.json`, pinned to
one FFmpeg revision/variant with archive SHA-256 checksums. `tools/prepare_ffmpeg.py` downloads only during explicit
developer/CI dependency restore, before CMake configuration, into ignored `external/ffmpeg/<build>/<platform>`.
An SDK inventory stamp detects subsequent payload changes; a cached archive permits offline restoration.
`cmake/FFmpegSDK.cmake` verifies the SDK without downloading and assigns exact headers, libraries and tools,
replacing stale tool-cache selections. `FFmpeg_ROOT` can select another restored location (CMake cache, then
environment); it cannot select an unrelated version. Both platforms use the
tracked SQLite amalgamation and initialized CLI11/spdlog submodules. TagLib is fetched by CMake at a pinned
revision. Each build checks GitHub for a newer stable release, reports it without changing the pin, and continues
if the check is unavailable. Builds also report selected external dependency versions, distinguishing FFmpeg
headers from the configured executable. ZLIB is optional in that dependency, so compressed ID3 frame support depends on build-time ZLIB
availability.

### Bundled runtime and packages

`cmake --install` stages the application, matching `ffmpeg`/`ffprobe`, configuration template, SDK lock and notices.
Windows installs SDK DLLs and the Release MSVC runtime beside the executables. Linux places shared objects in
`lib/AudioLibraryToolkit`; application/tools use `$ORIGIN/../lib/AudioLibraryToolkit`, and private libraries use their
own `$ORIGIN` RUNPATH because ELF RUNPATH is not inherited transitively. Installation discovers and copies non-system
dependencies, including the C++ runtime; glibc/loader and documented OS baseline dependencies remain system-provided.
The prepared SDK is never patched: RPATH changes apply only to staged copies.

At startup, `FFmpegRuntime::ValidateLibraries` checks the five linked FFmpeg API versions and loaded locations against
the build and private runtime directory. Windows resolves loaded versioned DLL modules explicitly (an imported
function address can identify an executable thunk); Linux uses `dladdr`. Missing ordinary imports can stop the OS
loader before application diagnostics run. Worker startup diagnostics stay on stderr, never protocol stdout.
Conversion selects the sibling encoder via `PlatformUtils::ExecutableDirectory`, not argv[0], cwd or PATH, and checks
its build identity, encoder-statistics options and required FLAC/MP3 encoder. An absolute external override warns and
opts out of encoder-version consistency only; it cannot replace the linked libraries. CLI, menu and worker share this
policy. There is no runtime download or silent fallback.

`tools/package_application.py` installs into a clean temporary tree and writes a ZIP (Windows) or tar.gz (Linux), with
a hashed runtime inventory. Normal packaging requires Release configuration and matching, reviewed source records
in `cmake/ffmpeg-redistribution.json`; matching source companion archives are copied alongside the runtime archive.
The current provenance record is pending: exact FFmpeg/dependency sources, patches and build materials have not been
fully established. `--development` explicitly creates local/test artifacts, not a redistribution approval.
See `THIRD_PARTY_NOTICES.md` and F-013. Binaries/downloads are not committed or represented by a Git submodule.
CMake remains the only build description; Visual Studio opens the CMake presets directly.

CTest registers the Python integration suite and native preservation/warning regression tests. The native tests link
`AudioLibraryToolkitCore` rather than IDE-generated object files; `tests/run_native_regression.py` creates temporary audio
fixtures using FFmpeg. `tests/audio_library_integration.py` also generates disposable fixtures. See README for presets and
prerequisites. CI uses Ubuntu 24.04 and Windows runners for Debug and Release.

## Extension points

Adding an output target (`AudioTarget` value): per-target names, extensions, codecs and encoders come from the
helpers in `include/conversion/ConversionOptions.h` (`AudioTargetKey`, `AudioTargetExtension`, `AudioTargetEncoder`,
`IsLossyTarget`), and lossy-only behaviour branches on `IsLossyTarget`. Format-specific encoder arguments, tag writing
and gain tags still need each site below updated:

| Concern | Site |
|---|---|
| CLI choice and option validation | `app/CommandLine.cpp#ParseCommandLine` |
| Worker request (when exposed) and shared CLI/worker dispatch | `docs/api/worker-protocol-v1.md`, `app/WorkerProtocol.cpp#makeOptions`, `app/ApplicationServices.cpp#ApplicationServices::Run` |
| Output tree name (`normalized-flac`/`converted-mp3`/`converted-opus`/`converted-aac`) | `common/OutputLayout.h#OutputLayout::Conversion` |
| Menu entry, prompts, preview text | `app/AudioLibraryToolkitMain.cpp#GetUserAction`, `app/AudioLibraryToolkitMain.cpp#ConfigureManualMp3`, `app/AudioLibraryToolkitMain.cpp#ShowConversionPreview` |
| Accepted inputs, target extension, sidecar decision | `conversion/FolderConvert.cpp#FolderConvert::PrepareConversion` |
| Audit `target` value, sidecar verification | `conversion/FolderConvert.cpp#writeAudit`, `conversion/FolderConvert.cpp#FolderConvert::ExecuteConversion` |
| Encoder arguments | `conversion/MediaConversionTask.cpp#conversionArguments` |
| Input gate, sidecar, output verification | `conversion/MediaConversionTask.cpp#MediaConversionTask::ConvertFile` |
| Metadata preservation rules | `metadata/PreservationAudit.cpp#PreservationAudit::Compare` |

For a conversion option, follow `include/conversion/ConversionOptions.h#ConversionOptions` through the applicable
rows above. Other CLI options use their owning command's options, not the conversion menu.

## Knowledge links

Conversion safety: K-041, K-048, K-056, K-029, K-097, K-032, K-038. Format tuning: K-084. Manual menu: K-024. Catalog/DB: K-042, K-130, K-129, K-115, K-120, K-121, K-050, K-111. Platform/build: K-006, K-110, K-069, K-062, K-033.
Only live entries are listed; superseded history is in `docs/knowledge/index.md` under "Closed".
