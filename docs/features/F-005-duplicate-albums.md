# F-005: Find duplicate albums

Status: active

## Behaviour
Loads generated album JSON v2 (and legacy ffprobe-style batches) and finds duplicate albums that share a normalized
album name (case, accents and punctuation ignored; most common track tag, folder name fallback), a MusicBrainz release
ID, or a stored FLAC MD5. Tracks are paired by MD5, disc/track number, title, then duration within the larger of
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
Unknown values are not proof of equality. Exact confidence means equal stored FLAC MD5s, not byte-identical files or
fresh verification. Higher bitrate/resolution/size or a lossless format does not establish original source quality.
No signal-quality analysis, automatic quality ranking or keep/delete recommendation is performed.
Malformed album/track structures or catalog records without usable audio technical metadata fail JSON loading rather
than being silently skipped. Manifest-marked scans validate the complete batch set, batch hashes, and referenced
metadata archives separately for each input directory before matching across all active libraries.
Split album fragments are validated and reassembled before matching; incomplete or
inconsistent fragments fail the operation. Legacy batches without a manifest ID remain readable. With `--open` (CLI)
or once for the current group in the menu, the folders are opened in the file manager. `--report <file>` writes a
[version 1 JSON report](../schemas/duplicate-report-v1.schema.json) with statistics, aliases, groups, evidence and
track pairings, plus a `context` block describing the compared collections (source folder, album/track counts,
albums found in groups) and matcher settings; an existing file is never overwritten.
Optional per-group `albumDetails` expose the same current metadata and a recursive folder inventory to report
consumers: full scoped tag values, audio/file properties, missing/changed track flags and the original scan records
for artwork descriptors, raw native tags and integrity/hash findings. Reports additionally probe nested CD/bonus
tracks for comparison only (not matching/confidence) and hash non-audio regular files for exact companion-content
comparison. Links are listed but not followed. No artwork bytes or fresh audio integrity verification is included.
Older immediate-only reports and reports without details remain usable for basic review.
The report must be outside every source library. Legacy input without trusted library-root metadata cannot be reported.

Menu JSON inputs come from `OutDirectory/catalog-json/<mediaName>`. If that library directory is absent, the menu
can read the previous `OutDirectory/<mediaName>` scan directory with a warning. An empty or corrupt current catalog
does not fall back to old data, and the two locations are never merged. CLI JSON inputs remain explicit.
Before matching, menu option 3 inventories configured collections and orphan catalogs. It defaults to configured,
active, fully validated collections; incomplete, running/interrupted, missing-source and legacy catalogs remain
visible with a non-ready reason and cannot be selected. The user can toggle any set of ready collections for that run.
Worker `listCatalogs` exposes the same inventory, and `duplicates` accepts either one explicit catalog directory or
`jsonDirectories` for a selected set; each catalog's manifest and batches validate independently before cross-catalog
matching. A configured entry without a `catalog-json/<mediaName>` folder resolves to the folder whose scan report
records its source path (for example a catalog built by `scan <path>`). Worker `removeCatalog` deletes an orphan catalog
folder that contains only generated catalog files; configured, scanning or foreign-content folders are refused.

Menu option 3 pauses after each group. Press Enter (or type `CONTINUE`) for the next group, or `STOP` to finish;
EOF also stops safely. Choose an album number (while more than one album remains) to preview copying that entire album
folder, including artwork, playlists and subfolders, to a unique folder under `OutDirectory/quarantine`. Only typing
`COPY` at the second confirmation executes the copy. Menu quarantine is copy-only (K-083): the original album is
never modified, renamed or deleted; delete it yourself after review if wanted. The complete copy is verified
byte-for-byte, including when output is on a different drive. No existing destination is overwritten.
Each copy has a `move.json` receipt (`copying` or `completed`; the historical file name is kept). The group list is
shown again with quarantined albums marked; direct match relationships are displayed, and a selection that would
disconnect the remaining group is refused. Later pairs involving the quarantined folder or its descendants are skipped.
Library roots, nested/aliased pairs, album links and linked contents, and source/output overlap are refused.
Catalog JSON and databases are not changed: after deleting reviewed originals yourself, rerun option 2. Option 4
reimports current albums but retains database albums absent from the import.

Worker clients (F-012) can also provide album paths explicitly selected from a duplicate report. The backend
recomputes current groups, requires each selected album to belong to exactly one current group, rejects nested
selections, and preserves the one-album-kept and direct-match-connectivity checks before delegating the verified copy
to `DuplicateReview::ReviewGroup`. Unselected albums are not copied. By default the selection is copied and no source
album is changed. A worker request with `duplicateSelectionAction: "move"` (the Desktop "Move selected" action) is the
only operation allowed to change a source library (K-083): each selected album is copied to
`OutDirectory/removed-duplicates`, verified, then its unchanged source entries are removed. Selecting every album of a
group refuses the whole request before any change. This path requires active source library roots and an output root;
catalog JSON and databases are not rewritten, so scan again after a move.

## Entry points
- `AudioLibraryToolkit duplicates <json dir> [<json dir> ...] [--open] [--report <file>]` → `app/AudioLibraryToolkitMain.cpp#RunWithArguments`
- Menu option 3 → `app/AudioLibraryToolkitMain.cpp#ScanFolderProcessJSONAndFindDuplicates`
- Worker-selected quarantine or move → `app/WorkerProtocol.cpp#WorkerProtocol::Run` → `app/AudioLibraryToolkitMain.cpp#ScanFolderProcessJSONAndFindDuplicates`
- Worker catalog inventory → `app/WorkerProtocol.cpp#WorkerProtocol::Run` → `app/AudioLibraryToolkitMain.cpp#ApplicationServiceOperations::ListCatalogs`
- `duplicates/DuplicateMatcher.cpp#DuplicateMatcher::FindDuplicates`
- `duplicates/DuplicateComparison.cpp#DuplicateComparison::DescribeAlbum`, `duplicates/DuplicateComparison.cpp#DuplicateComparison::DescribePair`
- `duplicates/DuplicateReview.cpp#DuplicateReview::ReviewGroup`

## Design and knowledge
- DESIGN: `AudioLibraryToolkit/DESIGN.md` → Duplicates
- Knowledge: K-083 (source libraries are read-only except confirmed worker duplicate moves; explicit selections and
  direct-match connectivity); K-065 (operation layout and legacy catalog compatibility)
- Related config under `Duplicates`: `MinMatchingTracksForDuplicate`, `SizeMatchPercentageThreshold`,
  `DuplicateDurationToleranceSeconds`, `DuplicateFuzzyNames`, `DuplicateStripEditionText`,
  `DuplicatePartialMatches`, `DuplicatePartialMinCoverage`.

## Acceptance checks
- [ ] Two copies of the same album in different folders are reported once; three copies form one group of three pairs.
- [ ] An album folder loaded twice through overlapping libraries is not reported as its own duplicate.
- [ ] Accent/case differences and reordered tracks still match; pairing maximizes matched tracks when duration
      tolerances overlap; unequal track counts match only with partial matching.
- [ ] Same album name with different artists is not reported unless MusicBrainz or FLAC MD5 agree.
- [ ] `--report` writes the groups and track pairings, refuses an existing report file and any path inside a source
      library, and fails safely for legacy inputs without trusted library roots.
- [ ] CLI duplicates and menu review without a confirmed copy create or change no files.
- [ ] CLI without `--open` opens no folders.
- [ ] Menu option 3 reads option 2's `catalog-json` output; legacy fallback occurs only if that library folder is absent.
- [ ] Menu option 3 defaults to ready active catalogs, lets the user toggle any ready set, and displays incomplete
      catalogs as non-selectable with a reason; the worker inventory reports ready only after complete validation.
- [ ] `listCatalogs` reports configured and orphan catalogs without writing, and `duplicates` matches the selected
      `jsonDirectories` set while validating each directory independently.
- [ ] Catalog inventory emits structured progress for collections and batch/album-record loading without rescanning audio.
- [ ] A folder-named catalog whose scan report source matches a configured entry is reported under that entry, not
      as an orphan; `removeCatalog` deletes a generated-only orphan and refuses configured or foreign-content folders.
- [ ] Empty JSON directory exits non-zero.
- [ ] Malformed track metadata fails loading instead of producing partial duplicate results.
- [ ] Missing, extra, or modified manifest-marked batches and missing/corrupt referenced archives fail before matching.
- [ ] Menu option 3 accepts multiple libraries with separate manifests and rejects a missing or changed batch in either library before matching.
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
- [x] Worker move removes only the selected albums after a verified copy to `removed-duplicates`, refuses selecting
      every album of a group without changing anything, and keeps the verified copy when source removal fails.

## Known limitations
- Detailed reports are snapshots at Find time, not live folder browsers; artwork is described, not visually compared.
- Menu results are logged only; CLI and worker clients can write a JSON report.
- Stored FLAC MD5s are trusted as recorded; they are not re-verified by decoding. No acoustic fingerprinting.
- Requires the source folders recorded in JSON to still exist.
- Quarantine requires enough free output space for a complete album copy. Menu and CLI never remove originals; only a confirmed worker move does. Move connectivity is validated per group, so
  a later group can be refused after earlier groups were moved.
- No catalog rewrite is performed; inspect `move.json` after interruption. Do not edit folders during a copy.
