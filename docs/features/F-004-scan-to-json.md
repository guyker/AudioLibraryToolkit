# F-004: Catalog extraction and JSON export

Status: active

## Behaviour
`catalog` discovers album folders under a library, including audio files directly under the library root, and reads the
case-insensitively matched extensions in `CatalogExtensions` (default `.flac` and `.mp3`) with TagLib. Preparation
fails if the library root or any discovered source entry is a symlink or reparse point, including regular-file links;
links are not followed or cataloged as their targets. Folders deeper than `RecursionDirectorySearchDepth` below the
library root are not cataloged or traversed; each depth-limited folder is logged, counted in the menu option 2 preview
and recorded in `scan-report.json` as a `scan_depth_limit_skipped` warning with its `affectedPath`. M4A/MP4,
Ogg/Opus, WavPack/APE, WAV and AIFF can be enabled explicitly for TagLib property extraction. Each track uses catalog schema v2:
technical properties, normalized tag arrays, raw scoped tag entries, selected extraction-group coverage, and explicit support and analysis status. FLAC
and MP3 also expose picture descriptors with SHA-256 for available embedded payloads; linked artwork is not fetched.
Chapter boundaries and tags are read through the linked FFmpeg libraries. The contract is
`docs/schemas/media-catalog-v2.schema.json`; it does not contain picture payloads or claim byte-complete native
metadata inventory.
This is a TagLib/linked-FFmpeg catalog, not a raw FFmpeg JSON dump. Standard extraction is published to the shared
SQLite catalog; optional JSON batches are written under `catalog-json/library-<identity-digest>/`.
Extraction always includes G1 identity, G2 technical properties, G3 normalized tags and G5 structure. Optional
groups are G4 raw tag entries, G6 validation findings, G7 integrity decode/hashes and G8 signal measurements.
Standard enables G4/G6, Verify adds G7, and Analyze adds G7/G8; CLI `--include-group` and `--exclude-group`,
worker `groupOverrides`, and the menu/Desktop advanced controls override optional groups for one run. Signal
requires integrity. A record's `extractionGroups` identifies the groups actually present; incremental reuse requires
coverage of every group requested by the current run. FLAC native-byte archives are a separate optional export, not
an extraction group.
Per-record non-fatal diagnostics are included with their records; a run-scoped
`catalog-reports/library-<identity-digest>/<run-id>/scan-report.json` records run status, counts, timing, and path-linked diagnostics for both
successful and failed scans using `docs/schemas/scan-report-v3.schema.json`. The report distinguishes accepted audio
from skipped regular files by lowercase extension within the traversed directories. On Windows, output installation
uses bounded retries for sharing, lock and access-denied errors; a persistent failure still fails publication rather
than hiding the error or deleting the previous report. A report failure after SQLite commits does not undo that commit.
A failed extraction does not
publish partial SQLite rows or install staged JSON, preserving the prior catalog and generated JSON set; the report is
written separately when the output directory is available. Report counts distinguish discovered albums/tracks,
successfully serialized albums/tracks, staged
batches, and installed batches. Discovery counts can be partial if enumeration fails. Library-level diagnostics omit
`albumPath`. Filesystem diagnostics carry an `affectedPath` and native error code/category when available; track paths also populate `filePath`. FFmpeg warnings/errors without a thread-local file context are captured
at scan scope and intentionally remain unattributed to a track.
Those warnings/errors are also written to the per-request session log, explicitly marked as unattributed; file-scoped
TagLib/FFmpeg diagnostics include their source path. TagLib's verbose debug messages are kept in the detailed log.
FFmpeg warnings (including estimated MP3 duration) are written only to the session log at warning level, not to the
console; errors remain visible. The warnings retain their source/stage and severity in the structured report,
including for parallel reads. Progress and scan completion remain visible.
Redirected scan output contains no animated terminal sequences, and `scan-report.json` remains the structured
diagnostic record (F-010).
Live phase progress includes cache preparation, discovery, collection, library-wide metadata/requested decode and
publication. Metadata totals do not restart at batch boundaries; reused records count as processed. Parallel activity
identifies a representative latest file, not a sequential current track (F-010/F-012).
FFmpeg format and stream tags are included with separate source scopes; older incremental records are reread to
populate this inventory. A JSON export writes `scan-manifest.json`, which inventories its batches by
filename, size, and SHA-256. Separate byte-exact native FLAC metadata archives are optional and default to off via
`ScanFlacMetadataArchives` (`none`, `binary`, `json` or `both`); menu option 2 asks for a per-run choice, CLI
`catalog --archive-format binary|json|both` (or `--store archive` for binary) and worker `archiveFlacMetadata`
select the archive format. `binary` writes restorable `.flac-metadata` files, `json` readable `.flac-metadata.json`
files, `both` the two. When enabled, each archive run has its own manifest under
`catalog-archives/library-<identity-digest>/<run-id>/`; the JSON export manifest records that it does not own archives.
Album records carry the JSON manifest scan ID. Operations consuming JSON exports validate the complete batch set and
hashes before use. Native FLAC archives retain
the original FLAC marker, metadata blocks, and recognized leading/trailing ID3/APE tags without copying audio;
when archiving is enabled, unsupported formats and counts are listed in the archive manifest and scan warnings.
Archives are run-scoped: later scans, including archive-disabled scans, do not replace or retire prior runs.

The reader records findings for missing title/artist/album tags, malformed track/disc numbers, non-ISO dates,
malformed MusicBrainz UUIDs, ISRCs and EAN/UPC/GTIN check digits, inconsistent album-level tags within a directory,
and duplicate/gapped per-disc track numbering or inconsistent/mismatched declared totals. These findings do not
discard otherwise usable records or claim that a folder is a complete album. When asynchronous metadata reads are enabled,
a bounded worker pool is reused across albums within each metadata batch. Integrity and analysis reads can decode each
track after its metadata read completes, with decode concurrency limited independently by `DecodeWorkers`; when
asynchronous reads are disabled, metadata remains serial and requested decodes still use their bounded worker pool.
A positive
`MetadataScanMaxThreads` sets the cap; the default value `0` selects hardware concurrency (falling back to 4).
The optional JSON sink writes batches of up to `AlbumsSplitThreshold` albums to
`OutDirectory/catalog-json/library-<identity-digest>/media_out_<name>[_<n>].json`. Generated JSON is installed
through staging, backup and rollback, independently of SQLite publication. The RapidJSON writer escapes control
characters and omits unavailable optional fields instead of fabricating zero values. The `standard` profile is the
default; `verify` adds full-decode integrity and `analyze` adds signal-statistics analysis. Decode failures are
retained in the record without discarding successfully read tags.
If discovery cannot read a directory, writing a JSON batch fails, or any accepted track has a read error or lacks usable audio technical metadata, the scan fails
before installing staged JSON, leaving the previous generated files unchanged.
**Error policy.** That strict behaviour is the default. With `--continue-on-error` (worker `continueOnError`) an
unreadable track is left out of the publication instead: its previous record and album are kept, the readable
tracks are committed, and the track is recorded in `catalog_failures` with stage, code, message and an attempt
count. The run ends `failed` (exit 1) with a `catalog-tracks-failed` diagnostic; the worker `catalogFailures`
action lists the recorded tracks, and a later run that reads a track clears its record. `--max-errors N` pauses
an active job (`error-limit`) after N unreadable tracks without publishing. Directory and output errors still fail.
Album objects include the source `"Library Root"` for stable downstream identity. With incremental cataloging enabled,
unchanged records are reused only when the source path, file size, full-precision modification time match and the
cached profile is the requested profile or higher; `catalog --full-rescan` forces metadata rereads.
`Tools.FFmpeg.Analysis` configures true-peak work and the leading/trailing silence threshold for the analysis tier.
Changing either invalidates cached analysis measurements; old records without those configuration indicators are
reread. Turning true peak off keeps sample-peak and integrity checks. `Tools.FFmpeg.Probe` controls linked-library
metadata probe budgets, not the stricter repair decoder.
Set `JsonBatchTargetBytes` to a positive hard byte limit; the default 0 disables size-based splitting. Albums that
exceed it are split into indexed track fragments. If one track and its envelope cannot fit, the scan fails and
preserves prior catalog files. Duplicate detection reads committed SQLite, not JSON exports. Optional JSON consumers validate the complete manifest
inventory and then reassemble fragment sets before use.

Menu option 2 ("Catalog library") uses the same SQLite-first operation as CLI/worker `catalog`. SQLite publication
uses the in-memory records and does not require JSON or FLAC archives. Optional exports install independently of
the SQLite commit, and a per-run report identifies whether SQLite was committed when an export fails.

## Entry points
- `AudioLibraryToolkit catalog <library-id-or-path...> [--profile standard|verify|analyze] [--include-group name] [--exclude-group name] [--store json,archive] [--continue-on-error [--max-errors N]] [--output-dir]` and worker `catalog` → `app/AudioLibraryToolkitMain.cpp#ApplicationServiceOperations::Catalog`
- Recorded failures: worker database action `catalogFailures` → `catalog/CatalogDatabase.cpp#CatalogDatabase::ReadFailures`
- Menu option 2 → `app/AudioLibraryToolkitMain.cpp#CatalogConfiguredLibraries`, `app/AudioLibraryToolkitMain.cpp#installGeneratedFiles`
- `catalog/AlbumCollection.cpp#AlbumCollection::LoadAlbumsCo`, `catalog/AlbumCollection.cpp#AlbumCollection::ImportMetadata`,
  `catalog/AlbumCollection.cpp#AlbumCollection::SaveAlbumsToJSON`
- `metadata/TagLibReader.cpp#TagLibReader::Read`, `catalog/MediaRecordJson.cpp#SerializeMediaRecord`

## Design and knowledge
- DESIGN: `AudioLibraryToolkit/DESIGN.md` → Catalog extraction and optional exports; Files and schemas (album JSON)
- Schema: `docs/schemas/media-catalog-v2.schema.json`
- Manifest schema: `docs/schemas/scan-manifest-v1.schema.json`
- Scan report schema: `docs/schemas/scan-report-v3.schema.json` (versions 1 and 2 remain available for older reports)
- K-051 manifest-owned scan output replacement; K-122 opt-in FLAC metadata archives; K-035 fail scans before installing incomplete metadata; K-120 shared catalog storage; K-123 mandatory evidence and optional group coverage;
  K-058 source symlink/reparse-point rejection

## Acceptance checks
- [x] Changing silence/true-peak settings reanalyzes unchanged files and produces the configured measurements;
      repeating the same settings reuses the refreshed records without changing source bytes.
- [ ] Output JSON validates against the v2 schema and contains one object per album with non-empty `Tracks`.
- [ ] Menu and CLI `catalog` publish SQLite and optionally export under `catalog-json/library-<identity-digest>`;
      menu option 3 reads SQLite rather than JSON.
- [ ] A failed scan leaves the previous `media_out_*.json` files unchanged.
- [ ] Successful scans write a completed `scan-report.json` with discovered, serialized, staged, installed, and diagnostic counts.
- [ ] Scan reports list every discovered regular file excluded by `CatalogExtensions` with its library-relative path,
      lowercase extension, reason, and size when available; files below depth-limited folders are explicitly outside
      this inventory. The report validates against schema version 3.
- [ ] Failed scans preserve prior generated JSON and identify the failing album/track plus the underlying diagnostic in `scan-report.json`.
- [ ] Successful and failed integration reports validate against the scan-report JSON Schema.
- [ ] An unreadable album directory or failed JSON write fails the scan without replacing previous batches.
- [ ] Supported extensions are matched case-insensitively.
- [ ] Repeated tag values remain separate array values; raw tag scope and ID3 frame identities are retained where available.
- [ ] Embedded FLAC/MP3 picture descriptors are present without duplicating image payload bytes; chapter timing and tags are retained when supported.
- [ ] Generated malformed numbers, dates, MBIDs, ISRCs and barcodes produce findings without dropping their audio records.
- [ ] Different album-level tags among tracks in one directory produce findings without choosing an authoritative value.
- [ ] Generated duplicate/gapped track-number fixtures and declared-total mismatches produce album findings without dropping tracks.
- [ ] Audio files directly under the library root are included.
- [ ] Folders beyond `RecursionDirectorySearchDepth`, and their descendants, are not cataloged and are reported as warning diagnostics with their path.
- [ ] A source file or directory symlink/reparse point fails the scan before catalog installation; it is not followed or silently skipped.
- [ ] Control characters in tag names/values round-trip through generated JSON.
- [ ] Missing optional values remain absent; catalog-tier integrity and analysis statuses are `not_run`.
- [ ] Integrity scans report decode status, decoded samples, and file/PCM SHA-256; decode failures retain a failure position when available.
- [ ] FLAC STREAMINFO zero sample counts and all-zero MD5 signatures are treated as unknown, not corruption.
- [ ] Analysis scans emit per-channel signal measurements and report zero-padded-hi-res evidence without claiming universal quality.
- [ ] Generated sine, leading/trailing silence, and full-scale integer fixtures verify loudness, silence, and clipping measurements within tolerances.
- [ ] A malformed or unusable accepted track fails the scan instead of installing an incomplete catalog.
- [ ] With `--continue-on-error`, an unreadable track keeps its previous SQLite record and album, readable tracks are
      committed, the run exits 1 with `catalog-tracks-failed`, and `catalogFailures` lists the track with its attempt
      count; a later successful read clears it; `--max-errors 1` pauses the job (`error-limit`) without publishing.
- [ ] A TagLib extraction failure reports the source path and underlying diagnostic.
- [ ] Session logs retain contextual TagLib/FFmpeg diagnostics without assigning unscoped errors to a track; redirected output has no terminal control sequences (F-010).
- [ ] Output directory overlapping the source library is rejected.
- [ ] On Windows, catalog reports, JSON exports and run-scoped archives work under near-limit and longer output paths.
- [ ] Windows publication survives a short-lived source or destination file lock; persistent locks preserve the
      previous report and staging, and no-overwrite still rejects an existing destination (`scoped-current-directory`).
- [ ] With the byte target disabled, batch count = ceil(albums / `AlbumsSplitThreshold`).
- [ ] With a byte limit, all batches fit, large albums reassemble correctly, and an oversized track fails safely.
- [ ] Archive export defaults to off; menu choice and CLI flags override the configured default without changing catalog tags.
- [ ] A successful JSON export writes a manifest whose batch hashes/sizes match the complete batch set; enabled archives have a separate run-scoped manifest and verify against native FLAC sources.
- [ ] Every record declares its extracted groups; mandatory groups remain present, optional group overrides are honored, signal without integrity is rejected, and incremental reuse rereads records that lack requested coverage.
- [ ] Missing or modified JSON batches fail before an export consumer uses them; damaged archive manifests fail archive validation.
- [ ] With archiving enabled, unsupported formats are identified and counted without claiming byte-exact archive coverage.
- [ ] An extraction failure preserves prior SQLite rows and installed exports. A JSON or archive publication failure does not roll back SQLite; failed JSON replacement preserves the previous manifest and batches, and archive publication leaves earlier run-scoped archives intact.
- [ ] A later scan, including one with archives disabled, leaves prior run-scoped archives unchanged.
- [ ] With `JsonBatchTargetBytes=0`, serialization streams the album wrapper and one track record at a time.
- [ ] Missing, duplicate, inconsistent or mixed album fragments are rejected before JSON export consumption.
- [ ] With async metadata reads enabled, scan succeeds when the configured worker cap is lower than the album's track count.
- [ ] Same-size source edits within one second invalidate incremental cache records, and album-level findings are recomputed after cache reuse.

## Known limitations
- `CatalogExtensions` defaults to `.flac` and `.mp3`; other formats require explicit opt-in.
- `rawTags` contains decoded tag entries, not byte-exact source metadata. When enabled, archives cover native FLAC only; MP3 and other formats are listed as unsupported for byte-exact archive coverage.
- Files and paths skipped because their extensions are not configured are not currently emitted in a separate discovery inventory.
- Scan diagnostics cover surfaced read, probe, decode, serialization, and installation errors; they are not a complete dump of all FFmpeg log levels or an exhaustive inventory of skipped files.
- Unscoped FFmpeg warnings/errors are recorded at scan scope, not guessed to belong to a track. Scan preflight and
  report-write failures attempt a report in a safe system temporary directory; failures before the scan is
  initialized, or when that directory is unavailable or overlaps a source library, can only be logged.
- The manifest detects output changes relative to the generated inventory; it is not a signed authenticity mechanism.
- JSON exports are optional; duplicate matching reads SQLite directly and does not consume JSON batches.
- Compressed ID3 frame handling depends on whether the build includes ZLIB.
- Analysis includes per-track EBU R128 values when the filter is available, sample statistics and a fixed -60 dBFS leading/trailing silence threshold; it does not calculate album loudness or detect upsampling/lossy-origin cutoffs.
- True effective resolution, Chromaprint fingerprints, full native block inventory, and some planned quality heuristics remain unavailable.
