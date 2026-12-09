# F-005: Find duplicate albums

Status: active

## Behaviour
Reads committed shared-SQLite catalog records and finds duplicate albums that share a normalized
album name (case, accents and punctuation ignored; most common track tag, folder name fallback), a MusicBrainz release
ID, recorded decoded PCM SHA-256, or a stored FLAC MD5. Tracks prefer decoded PCM, then declared MD5 when PCM
is not available on both sides, then disc/track number, title and duration within the larger of
`DuplicateDurationToleranceSeconds` and `SizeMatchPercentageThreshold` percent (the legacy name does not mean file
size). Pairing maximizes the number of matched tracks; its deterministic search order prefers stronger evidence and
closer durations. Each match is graded exact, strong, probable or partial with its evidence, and matches are grouped so three
copies form one group. Different artists are rejected unless MusicBrainz or MD5 agree. The same physical folder loaded
twice is compared once; if its catalog content differs between the two loads (track names or full scanned records,
ignoring the library-relative path), a warning is printed. Fuzzy names, edition-text stripping and partial matches (unequal track counts, minimum
coverage) are opt-in. Matched tracks are then re-probed, with concurrent reads bounded by `MetadataScanMaxThreads`
(0 = hardware concurrency), and stream-property/tag comparisons logged per pair. Added and
missing tracks are reported, not substituted into the comparison. For v2 records, changes in size or available
modification time are flagged, but do not prove file identity; legacy records do not have this check. Candidate
selection reflects the scan, not subsequent changes. The CLI remains read-only.
Live progress separates catalog loading/validation, indexing, candidate generation, matching, re-probed comparison
and report generation. Selected quarantine adds inventory and copy/verification stages accumulated across selected
albums; progress never changes matching policy or authorizes an unselected copy (F-010/F-012).

The decision-focused console output includes a group recap immediately before the menu choice, with album numbers
matching the quarantine menu. It shows current album/release/artist/date/edition/label/catalog/MusicBrainz tags (including
variants across tracks), scanned/current/readable track counts, format/resolution variants, and total bytes and
duration for the readable scanned tracks only. Each direct pair starts with a prominent banner marking its scan-time
rule-based confidence and showing the relative scale; the active label uses normal-intensity black text with a distinct background colour on
interactive terminals. Redirected logs use the same plain-text banner, with no colour codes in the confidence line.
Exact/strong/probable are ordered tiers; partial is called out separately as coverage-only. The label is not a
probability. Each direct pair also shows confidence/reasons, matched coverage,
pairing methods, stored FLAC MD5 agreement/conflicts and recorded decoded-PCM hashes when available.
Track details always show current codec, sample rate, declared bit depth, channels/layout, reported bitrate, duration
delta/tolerance and file bytes, even when equal. Filenames, titles and disc/track tags expose reordered mappings;
unmatched tracks and missing paths are explicit. Current container and first-audio-stream tag differences are
printed without truncating values; equal tags are counted rather than repeatedly dumped. Multiple audio streams are
warned; artwork is not treated as audio.
Scan-only artwork descriptors, integrity statuses/errors and findings are summarized separately from current probes.
Changed/missing/added files trigger a rescan warning; added tracks remain uncompared.
In the console recap, other immediate files/folders (such as artwork, booklets and nested discs) are listed as uncompared; inspect them
before a whole-folder quarantine copy.
Unknown values are not proof of equality. Exact confidence means every track pair has equal recorded PCM SHA-256
or equal declared FLAC MD5, not byte-identical files or
fresh verification. Higher bitrate/resolution/size or a lossless format does not establish original source quality.
No signal-quality analysis, automatic quality ranking or keep/delete recommendation is performed.
Malformed catalog records without usable audio technical metadata fail matching rather than being silently skipped.
Split album fragments are reassembled before matching; incomplete or inconsistent fragments fail the operation. Folders open in
the file manager only when requested with `--open` (CLI) or `OPEN` during menu group review. `--report <file>` writes a
[version 1 JSON report](../schemas/duplicate-report-v1.schema.json) with statistics, aliases, groups, evidence and
track pairings, plus a `context` block describing the compared collections (source folder, committed run ID, commit
time, profile and generation, album/track counts, albums found in groups) and matcher settings; an existing file is
never overwritten. Selecting a committed library that has no current albums succeeds with zero groups.
Optional per-group `albumDetails` expose the same current metadata and a recursive folder inventory to report
consumers: full scoped tag values, audio/file properties, missing/changed track flags and the original scan records
for artwork descriptors, raw native tags and integrity/hash findings. Reports additionally probe nested CD/bonus
tracks for comparison only (not matching/confidence) and hash non-audio regular files for exact companion-content
comparison. Links are listed but not followed. No artwork bytes or fresh audio integrity verification is included.
Older immediate-only reports and reports without details remain usable for basic review.
The report must be outside every source library.

Interactive menu option 3 reads selected libraries from the shared SQLite catalog. A library is selectable only when
its stable configured ID exists, its current configured root matches the committed catalog root, and its latest full
run committed successfully. JSON exports are not required for menu duplicate matching.
CLI, worker, and menu duplicate operations reject simultaneously selected saved library roots that overlap before
reading or comparing their catalog rows; no overlapping source is silently dropped.

CLI and worker duplicate operations take one or more stable library IDs from the shared SQLite catalog.
Optional JSON exports are not duplicate-matching inputs. Worker `listCatalogs` returns the shared SQLite inventory.

The separate CLI `track-duplicates` and worker `trackDuplicates` operations report exact-content track groups without
changing album matching or quarantine connectivity. They use stored whole-file SHA-256 for byte identity and stored
decoded-PCM SHA-256 only when `decodeSupport` is `verified`; missing hashes are counted as insufficient evidence.
They never decode audio on demand or offer copy/delete actions, and can report committed snapshots without reopening
the source files. A separate report records selected run IDs and generations.

Menu option 3 pauses after each group. Press Enter (or type `CONTINUE`) for the next group, or `STOP` to finish;
EOF also stops safely. Choose an album number (while more than one album remains) to preview copying that entire album
folder, including artwork, playlists and subfolders, to a unique folder under `OutDirectory/quarantine`. Only typing
`COPY` at the second confirmation starts validation and copy. Before creating output, the menu and worker reread
cataloged tracks in the remaining group, check the immediate audio path set, size and modification time, and compare
fresh match evidence under the same policy. Any verified PCM hash must also match a fresh successful decode, and
a previously failed decode blocks copying. Changed evidence
requires recataloging and matching again. Quarantine is copy-only (K-109): the original album is
never modified, renamed or deleted; delete it yourself after review if wanted. The complete copy is verified
byte-for-byte, including when output is on a different drive. No existing destination is overwritten.
Each copy has a `move.json` receipt (`copying` or `completed`; the historical file name is kept). The group list is
shown again with quarantined albums marked; direct match relationships are displayed, and a selection that would
disconnect the remaining group is refused. Later pairs involving the quarantined folder or its descendants are skipped.
Library roots, nested/aliased pairs, album links and linked contents, and source/output overlap are refused.
Catalog JSON and the database are not changed by duplicate review. After deleting reviewed originals yourself,
rerun menu option 2 to update the shared catalog.

Worker clients (F-012) can also provide album paths explicitly selected from a duplicate report. The backend
recomputes current groups from the selected SQLite library IDs, requires each selected album to belong to exactly one current group, rejects nested
selections, and preserves the one-album-kept and direct-match-connectivity checks before delegating the verified copy
to `DuplicateReview::ReviewGroup`. Unselected albums are not copied. The source album is never changed. Selecting
every album of a group refuses the whole request before any copy. This path requires active source library roots and
an output root; catalog exports and database rows are not rewritten, so catalog again after source changes.
The obsolete worker `duplicateSelectionAction` parameter is rejected; there is no move/delete operation.

## Entry points
- `AudioLibraryToolkit duplicates --library-id <id> ... [--open] [--report <file>]` → `app/AudioLibraryToolkitMain.cpp#RunWithArguments`
- Menu option 3 → `app/AudioLibraryToolkitMain.cpp#RunLegacyMenu`, `catalog/CatalogDatabase.cpp#CatalogDatabase::ReadAlbums`
- Worker-selected quarantine copy → `app/WorkerProtocol.cpp#WorkerProtocol::Run` → `app/AudioLibraryToolkitMain.cpp#ProcessCatalogDuplicateAlbums`
- Worker catalog inventory → `app/WorkerProtocol.cpp#WorkerProtocol::Run` → `app/AudioLibraryToolkitMain.cpp#ApplicationServiceOperations::ListCatalogs`
- CLI `track-duplicates --library-id <id> ... --report <file>` and worker `trackDuplicates` → `app/AudioLibraryToolkitMain.cpp#ApplicationServiceOperations::FindCatalogTrackDuplicates`
- `duplicates/DuplicateMatcher.cpp#DuplicateMatcher::FindDuplicates`
- `duplicates/DuplicateComparison.cpp#DuplicateComparison::DescribeAlbum`, `duplicates/DuplicateComparison.cpp#DuplicateComparison::DescribePair`
- `duplicates/DuplicateReview.cpp#DuplicateReview::ReviewGroup`

## Design and knowledge
- DESIGN: `AudioLibraryToolkit/DESIGN.md` → Duplicates
- Knowledge: K-109 (source libraries stay read-only; duplicate review is copy-only);
  K-120 (operation-specific exports and shared catalog storage)
- Related config under `Duplicates`: `MinMatchingTracksForDuplicate`, `SizeMatchPercentageThreshold`,
  `DuplicateDurationToleranceSeconds`, `DuplicateFuzzyNames`, `DuplicateStripEditionText`,
  `DuplicatePartialMatches`, `DuplicatePartialMinCoverage`.

## Acceptance checks
- [ ] Two copies of the same album in different folders are reported once; three copies form one group of three pairs.
- [ ] CLI, worker and menu duplicate selection rejects overlapping library roots with a clear error before reading
      snapshots; it does not silently discard or deduplicate selected source records.
- [ ] Accent/case differences and reordered tracks still match; pairing maximizes matched tracks when duration
      tolerances overlap; unequal track counts match only with partial matching.
- [ ] Same album name with different artists is not reported unless MusicBrainz or FLAC MD5 agree.
- [ ] `--report` writes the groups and track pairings and refuses an existing report file or any path inside a source
      library.
- [ ] Track duplicate reports distinguish byte-identical and decoded-PCM-identical groups, report within/across album scope, and count missing evidence without treating it as equality.
- [ ] Menu duplicates use committed SQLite library IDs and continue to work when JSON exports are absent.
- [ ] CLI duplicates and menu review without a confirmed copy create or change no files.
- [ ] CLI without `--open` and interactive review without `OPEN` open no folders.
- [ ] Menu option 3 defaults to committed catalogs whose stable IDs and configured roots still match; unavailable
      libraries are shown as non-selectable with a reason.
- [ ] `listCatalogs` reports shared catalog readiness by stable library ID without rescanning audio.
- [ ] Missing or damaged JSON exports do not change SQLite catalog inventory or readiness.
- [ ] A relink or publication between selection and the album read requires refreshing the selection.
- [ ] CLI and worker requests reject JSON-directory duplicate inputs; matching uses only selected committed library IDs.
- [ ] A committed library with no current albums produces a successful zero-group result and report; an unknown ID still fails.
- [ ] Report `context.collections` records the committed run ID, commit time, profile and generation actually read.
- [ ] The menu preview shows the effective matching policy; read-only matching remains available during a catalog job.
- [ ] Running, paused and interrupted catalog jobs for selected libraries block confirmed quarantine copies;
      the refusal identifies the job, and no quarantine output is created by a refused copy.
- [ ] Malformed catalog track metadata fails instead of producing partial duplicate results.
- [ ] Menu option 3 selects multiple libraries by stable ID and matches from one shared SQLite snapshot.
- [ ] Unreadable re-probed tracks fail the command rather than producing a successful comparison.
- [ ] Compilations with the same track artists and different filename order remain candidates; nested album tracks do not affect parent matcher evidence.
- [ ] Recursive reports include deep artwork paths with current SHA-256 and nested CD/bonus metadata without changing matcher tracks.
- [ ] Failed nested inspection reports failure and leaves all source files unchanged; directory links are never traversed.
- [ ] If source track counts have changed since scanning (including an empty folder), comparison reports the mismatch without crashing or changing files.
- [ ] Renamed or added tracks are not substituted for cataloged tracks; a missing track does not shift later comparisons.
- [ ] Console recap album numbers match the menu; coverage and scan-only evidence are distinct from current properties.
- [ ] Each candidate highlights its active rule-based confidence; partial is labeled coverage-only, and redirected
      confidence output contains no ANSI colour codes.
- [ ] Equal technical properties remain visible; unknown bit depth is not printed as zero-bit or declared equal.
- [ ] Full differing tags, including long UTF-8 values and first-audio-stream tags, are readable; tag controls are escaped.
- [ ] Stale/missing/added files, unmatched tracks, hash conflicts and integrity findings are visible before a quarantine choice.
- [ ] Menu review waits for a valid choice after each group; EOF/STOP does not process further groups, and bridge
      removal cannot split the remaining direct-match graph.
- [ ] Only `COPY` after selecting an album number quarantines it; the last remaining album cannot be selected;
      selecting a bridge album that disconnects the remaining direct-match graph is refused; all bytes and
      nested/empty folders are copied.
- [x] Successful quarantine, cancellation, invalid choices, copy failures and unsafe paths leave every source library
      byte- and timestamp-identical, with no added or removed entries.
- [ ] Quarantining an album skips later pairs involving it or its descendants.
- [ ] Repeated names use separate destinations under `quarantine`; previous `deleted` output and the kept album remain unchanged.
- [ ] A `quarantine` output alias into any active library is refused without writing into that library.
- [x] Worker quarantine copies only explicitly selected album paths, recomputes current groups, verifies the copy,
      preserves direct-match-connectivity checks and leaves the source library unchanged.
- [x] Worker requests using the obsolete `duplicateSelectionAction` field are rejected without changing sources;
      supported selected-album requests copy only, preserve group connectivity, and keep sources byte-for-byte unchanged.

## Known limitations
- Detailed reports are snapshots at Find time, not live folder browsers; artwork is described, not visually compared.
- Menu results are logged only; CLI and worker clients can write a JSON report.
- Stored FLAC MD5s are trusted as recorded; they are not re-verified by decoding. No acoustic fingerprinting.
- Requires the source folders recorded in SQLite to still exist for matching or quarantine.
- Quarantine requires enough free output space for a complete album copy. No toolkit operation removes originals.
- No catalog rewrite is performed; inspect `move.json` after interruption. Do not edit folders during a copy.
