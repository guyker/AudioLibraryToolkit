# F-011: Repair FLAC/MP3 metadata and validate stream integrity

Status: active

## Behaviour
The `repair` command and menu option 4 (Inspect & repair files) inspect `.flac` and `.mp3` files against a catalog of metadata rules (see
DESIGN → Metadata repair). Fixable defects include redundant ID3/APE tags, duplicate or empty tags/frames,
fully redundant extra FLAC comment blocks, wrong picture MIME types or FLAC picture dimensions/depth, invalid FLAC seek tables and ID3v2.3 frames using
v2.4-only text encodings. Lyrics3 tags are reported, not removed. Tags are removed only when empty, exact duplicates,
or fully redundant; conflicting values
(including conflicting or semicolon-joined CDTOC), invalid comments, missing FLAC MD5, MP3 stream garbage,
unsupported ID3 layouts and unreadable files are reported for manual review. Integrity mode can also remove unframed
MP3 bytes before the first confirmed frame or after the last complete frame (before recognized trailing tags), but
only after strict PCM proof; a leading Xing/Info/VBRI carrier is review-only. `--rules <id,...>` limits the CLI to selected rules.
MP3 ID3v1 tags are kept by default for older players; remove redundant ones only with `--remove-id3v1`,
an explicit `--rules mp3.redundant-id3v1` selection, or the menu's per-run opt-in. Existing FLAC padding is
preserved and metadata shrinkage is absorbed into padding when possible.

With default settings repair writes only to a separate destination tree; source files are read-only and the inferred
audio bytes are copied unchanged, never decoded or re-encoded. Repaired files are written to
`<output-root>/repaired-metadata/<library-name>` (`--output-dir`, else `OutDirectory` for the CLI); only folders with a repair are
copied, retaining all other files unchanged. In menu option 4, repair outputs of different active libraries may not
overlap each other or another library's source; the run fails before installing anything. Existing nested output
symlinks/junctions that redirect destinations are rejected and checked again before staging and installation. The
source root and every discovered source entry must also be free of symlinks and reparse points, including
regular-file links; a link fails preparation rather than being followed or copied.

An additional, **off-by-default** FLAC recovery choice is available with `--recover-flac` or menu option 4
(`RECOVERY` after choosing **Create repaired copies**). It can correct eligible STREAMINFO block bounds, channel
count or precision, move a unique misplaced STREAMINFO to the front, and repair an overstated comment count or
a comment length corroborated by the final padding block. It preserves all compressed frames and requires the
original nonzero PCM MD5, original sample count, a complete CRC-checked frame walk and strict staged decoding.
No new digest is accepted as evidence. Run ordinary metadata cleanup separately if a recovery edit takes precedence.
Integrity `detect` can report recovery candidates without editing audio files. Missing STREAMINFO, raw frame
streams, midstream format changes and invalid block sizes that require rewriting frames remain review-only.
`repair-report.json` records findings, risk labels, separate unchanged/fix risk descriptions, file installation status,
and whether audio or metadata changed. It marks rules as planned until successfully installed, then as applied.
Open the printed `repair-summary.html` path to filter by issue, album folder, track or change. "Issues by severity"
groups findings by issue, highest severity first, then by album folder and track; each album shows whether all or only
some of its tracks have the issue, and each track links its other issues. "Albums by severity" lists only folders with
findings, highest severity first, with affected/total tracks, the issues present and tracks having more than one issue. Each issue states once
the risk of leaving it unchanged and of applying its fix. The report distinguishes verified installed repairs from failures, repairs not
attempted and findings left for review; audio byte verification does not imply equal player compatibility.
Option 4 defaults to **Inspect only**: configured fix modes become detect modes, and no repaired files are written.
Choose **Create repaired copies** to preview fixes and authorize installation with `RUN`. Both modes show finding
statistics in the console and save a searchable HTML preview per library
outside the source libraries. It includes every finding, with proposed edits, reasons and separate unchanged/fix
risks. Cancellation
keeps the preview without creating repair output. Existing
destinations are rejected unless `--overwrite` is specified. The CLI returns non-zero for manual-review findings or
operation failures.
Menu and CLI previews summarize existing destination conflicts without printing individual paths. Full file and
directory conflict paths are reserved for error-level session logging (F-010); sources and existing outputs are
unchanged when these conflicts block repair.
`--dry-run` prints the full JSON findings and planned actions without writing repair output; normal session logging
still applies. Inspection and staging use four workers by default; CLI `--jobs <1-16>` changes the limit.
Optionally, CLI and worker repair can use `--catalog-library-id` plus one or more exact `--catalog-finding` codes
(worker fields `catalogLibraryId` and `catalogFindingCodes`) to limit fresh inspection to matching committed catalog
records. The library must be active, have a committed full scan, and have the exact same source root as the repair
input. This is a candidate filter only: the repair engine re-inspects each selected current file, applies its normal
proof and installation rules, and never modifies the source. Preview and JSON/HTML reports identify the catalog run
and generation, state the selected scope and warn that unselected files were not inspected. New jobs pin the
generation; resume fails if the catalog changed.
Worker repair also accepts `repairPaths` (feature `repair.paths.v1`) for individual source-relative FLAC/MP3 files or
album folders. Selection narrows fresh inspection, not source-tree validation or unchanged companion copying.
It cannot be combined with the catalog finding filter. Missing, invalid, unsupported, duplicate, empty or fully
excluded targets fail without widening scope. Preview and JSON/HTML reports identify partial inspection; resume
retains the selection. A failure message is not repair proof, and selecting a file never authorizes a source edit.
Live progress identifies discovery, inspection, planning, verified installations and final report/publication phases.
Parallel details identify a representative latest active file rather than a sequential track. A strict source,
staged or inspection decode reports the fraction of input bytes read, and a recently measured file remains displayed.
Other work, including metadata-only edits, may have no measured file fraction. Encoding or inspection
completion never substitutes for successful installation; preview/run estimates follow F-012.
Before the preview, progress identifies the source folder and the discovery, inspection and planning phases.
Inspection shows completed/total files and a percentage; discovery/planning show counts without an invented total.
During execution, progress shows verified files installed out of all planned repairs and unchanged copies.
Each phase shows elapsed time and remains visibly active during long files. Progress is per library and per phase;
phases with a known total show a rough ETA. Interactive updates reuse one line; redirected output uses periodic snapshots instead
of terminal control sequences. Phase boundaries are retained in the session log in both modes.

## Entry points
- Enter `CATEGORIES` before the menu overwrite/ID3v1 choices, or pass `--metadata-mode`, `--integrity-mode`,
  `--container-mode`, `--decode-mode` to `repair`. Config `RepairCategories` and worker v1 `repairCategories` use
  the same members. Metadata and integrity support `off/detect/fix`; container and decode support `off/detect`.
  Built-ins are `fix/off/off/off`. `--recover-flac` requires integrity `detect` or `fix`. The equivalent
  run-only worker field is `recoverFlac` (`repair.flac-recovery.v1`). Rule filters narrow modes; they do not enable a disabled category.
- `repair <input> [--output-dir <directory>] [--overwrite] [--rules <ids>] [--remove-id3v1] [--recover-flac] [--dry-run] [--jobs <1-16>]` → `AudioLibraryToolkit/src/app/AudioLibraryToolkitMain.cpp#RunWithArgumentsImpl`
  → `AudioLibraryToolkit/src/repair/AudioRepair.cpp#AudioRepair::Prepare`, `AudioLibraryToolkit/src/repair/AudioRepair.cpp#AudioRepair::Execute`
- Optional catalog candidate filter: `repair <input> --catalog-library-id <id> --catalog-finding <code> [...]`
  → `AudioLibraryToolkit/src/app/ApplicationServices.cpp#resolveRepairCatalogCandidates` → `AudioRepair::Prepare`;
  worker `catalogLibraryId`/`catalogFindingCodes` advertises `repair.catalog-findings.v1`.
- Menu option 4 → `AudioLibraryToolkit/src/app/AudioLibraryToolkitMain.cpp#RepairConfiguredLibraries`

## Design and knowledge
- DESIGN: `AudioLibraryToolkit/DESIGN.md` → Metadata repair; rules in `AudioLibraryToolkit/src/repair/RepairRules.cpp#RepairRules::Analyze`
- Knowledge: K-133 explains opt-in FLAC source witnesses; K-081 records MP3 edge-cut proof and gapless limits.

## Acceptance checks
- [ ] A worker file selection repairs only that file; its unselected companions are copied byte-identically and
      unrelated folders are not copied. Album selection inspects included audio in that folder. Resume retains
      `repairPaths`; invalid or fully excluded targets fail, reports label partial scope, and source bytes never change.
- [ ] Identical duplicate CDTOC comments are reduced to one in the output; source bytes remain unchanged.
- [ ] Menu and CLI use `repaired-metadata/<library-name>`; previous `FIXED` output remains untouched.
- [ ] Fully redundant FLAC leading/trailing tags, valid empty comments, picture MIME/width/height/depth and invalid seek table are fixed; audio bytes unchanged; differing tag values are retained.
- [ ] Invalid FLAC comments are retained for review; a redundant comment block with a different vendor string is not removed.
- [ ] MP3 duplicate/empty frames, v2.3 text, custom-text, comment and lyrics encodings, and APIC MIME are fixed; audio bytes unchanged.
- [ ] Conflicting ID3v1 genres and artwork with a different picture role/description are retained; artwork is redundant only when type, description and bytes match.
- [ ] Combined ID3 text normalization and duplicate-frame removal do not create new duplicates; tag size and chapter offsets remain unchanged, or edits that do not fit are deferred for review.
- [ ] MP3 ID3v1 stays by default and is removed only when redundant and explicitly selected.
- [ ] FLAC padding remains available; metadata shrinkage preserves the audio offset where padding can absorb it.
- [ ] Dry-run prints every finding without creating repair output, and parallel and single-worker runs agree.
- [ ] Conflicting, joined CDTOC, non-redundant tags and unreadable files are reported without changing source files.
- [ ] Re-running repair on repaired output finds nothing to repair; unknown `--rules` ids are rejected.
- [ ] Only affected folders are copied and companion files remain byte-identical.
- [ ] Menu option 4 requires `RUN` and reports the output and completed repair count.
- [ ] A preview with more than 25 findings reports all of them in HTML without printing individual findings to the
      console. Cancelling leaves sources and `repaired-metadata` untouched, and an unsafe temporary location blocks repair.
- [ ] The HTML summary groups track findings by folder, shows compatibility cautions and never claims a failed or
      unattempted repair was verified and installed.
- [ ] Preview and post-repair reports show the same findings by issue (ordered by severity, then album and track) and by album (only albums with findings), mark whole-album versus partial findings and tracks with several issues, and state separate risks for leaving or fixing each issue; JSON distinguishes planned rules from successfully applied rules.
- [ ] Any source file/directory symlink or reparse point fails preparation; nested output links are rejected before writes.
- [ ] Existing output is rejected by default; `--overwrite` allows eligible destinations to be replaced.
- [ ] A retained `.repair-in-progress` marker blocks a run even with `--overwrite`, names the marker path, and leaves
      the marker, output and sources unchanged.
- [ ] A clean library publishes JSON (`no-repairs-needed`) and HTML reports, copies no audio, and removes the
      in-progress marker. Windows writer-close timestamp finalization does not cause a false publication failure;
      replaced temporaries and modified content still fail verification.
- [ ] On Windows, job identity and nested repaired files can be installed while output directory guards are held;
      marker cleanup refuses a replaced directory, and source files remain unchanged.
- [ ] Large destination conflict sets show only console counts/output locations and guidance; all conflict
      paths are retained in the session log when error-level file logging is enabled.
- [ ] Preparation displays progress before confirmation without writing repair output; cancellation keeps sources unchanged.
- [ ] Installation progress advances only after verification/installation and stops short of 100% on failure.
- [ ] A generated 24-bit/96 kHz FLAC with 4,186 appended zero bytes is clean in default metadata mode,
      reported with its exact byte interval in integrity detect mode, and restored byte-for-byte in integrity fix mode.
      The source remains unchanged; a missing or contradictory PCM witness never authorizes a failing-source trim.
- [ ] STREAMINFO and seek corrections retain the complete compressed frames; metadata detect mode does not silently
      apply a tag change during an integrity repair. Only a strictly verified installation lists applied rules.
- [ ] The pinned FLAC corpus checks default, detection and opt-in repair outcomes. Recovered files retain their
      original compressed program and authenticated PCM and pass reinspection; missing or contradictory witnesses
      refuse installation. Valid legacy Flake numbering and AVIF artwork are not reported as corruption.
- [ ] MP3 leading/trailing unframed bytes are removed only when frame parsing fixes the exact edit range and strict
      PCM proof passes; ID3v1/APE trailers remain byte-identical, and a leading Xing/Info/VBRI carrier is refused.
      Mid-stream gaps, truncated frames, CRC errors and VBR-header inconsistencies remain detection-only. A structural-only
      run has no full-decode result; explicitly requesting decode reports the whole-file result separately from installation.
- [ ] Catalog-guided repair requires a committed active library at the exact input root, rejects stale generation and
      missing selected files, freshly inspects only matched candidates, and labels reports/preview as partial scope;
      source bytes remain unchanged and catalog findings never bypass ordinary repair proof.

## Opt-in integrity behavior

Structural inspection checks actual native FLAC frame boundaries, CRCs, continuity, size/sample declarations and
seek targets. A proven post-frame fill region may be removed; unrecognized trailers, truncated frames and gaps
are not cut. Eligible FLAC field edits correct unambiguous declarations, fill a previously unknown MD5 or correct
a seek offset/length for an existing real sample target. Nonzero MD5 mismatches are never restamped. MP3 frame
boundaries, counts, VBR headers/tables, CRCs, embedded tags and parameter changes are diagnostic only, except that
unframed leading/trailing edge bytes have dedicated rules and may be removed after strict PCM proof. Recognized
external ID3v1/APE trailers are not part of the removed range. Leading data is not removed when the first frame has
a Xing/Info/VBRI carrier because dropping a prefix can alter gapless interpretation.
Container inspection distinguishes mismatches and empty/no-audio inputs under supported extensions; no renaming,
demuxing or discovery of other extensions. `decode=detect` checks whole-file decoding independently.

Each integrity edit requires an exact edit map, comparison of every unchanged byte, and a strict staged decode
with matching PCM and sample count. Without an original FLAC MD5 both whole files must decode cleanly and match.
For MP3, a failed strict source decode is eligible only when its rejected packet intersects the exact edge bytes being
removed and its partial PCM SHA-256/sample count matches the complete strict output; otherwise the fix is refused.
For ordinary FLAC integrity repair, the only exception is independently proven suffix fill with original nonzero MD5
and declared count matching the complete retained program. Explicit recovery additionally permits bounded declaration
or envelope fixes with those original witnesses and unchanged complete compressed frames. Default JSON stays schema 2. Non-default runs use
[schema 3](../schemas/repair-report-v3.schema.json), separating detections, pending/refused proofs and installed changes.
Both HTML views show the selected categories. Detect-only is not an edit; no structural finding is not a PCM certificate.

## Known limitations
- Only FLAC and MP3 are supported; only the first leading ID3v2 tag of an MP3 is rewritten.
- Different values are never reconciled automatically. MP3 stream edits are limited to proven unframed edge bytes;
  no VBR header insertion, CRC regeneration, re-encoding, sample insertion or deletion. Unknown or ambiguous data
  stays for review.
- Metadata-only mode intentionally does not parse FLAC frames or certify the stream. Enable integrity explicitly.
- Markerless streams, missing STREAMINFO, variable-format PCM transitions and invalid in-frame block sizes are not
  recovered by the byte-preserving repair operation. AVIF identification preserves the image as supplied; its
  dimensions, depth and palette are not inferred.
- Output staging uses held directory handles and no-follow file operations where supported; output paths are revalidated
  during preparation, staging, installation and reporting. A separate same-permission process deliberately moving
  directories between checks can still race ordinary filesystem operations.
