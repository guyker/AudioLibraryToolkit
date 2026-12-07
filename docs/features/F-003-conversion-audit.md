# F-003: Preservation audit, report and failure marking

Status: active

## Behaviour
Every conversion (F-001, F-002) writes `conversion-audit.json` to the library output folder, recording each planned
file, its install status and per-resource preservation result (tags, pictures, chapters, metadata blocks). Unchanged
copies are verified byte-for-byte, including unsupported audio retained by FLAC conversion. FLAC reports also list
`skippedUnchangedDirectories` (topmost folders with audio but no conversions, with file/audio counts); `"."`
denotes the library root. While running, a
`.conversion-in-progress` marker exists; it is removed on success.
Reports also record `updateMode`, `continueOnError` and `parallelJobs`, the counts `failed`, `upToDateAudio` and
`upToDateCompanions`, and `upToDate[]` (sources kept in update mode). In continue mode each failed file has
`status: failed` with its `errorType`; the report `status` becomes `completed-with-errors`, the marker is removed and
the folder is not renamed. Reports record `playlists` and the counts `plannedPlaylists`, `installedPlaylists` and
`upToDatePlaylists`; playlist files have `kind: playlist` (`status: skipped` when every track failed).
MP3 reports record `lossySources` (`skip`/`copy`/`transcode`), `counts.copiedLossyAudio` and `copiedLossyAudio[]`
(relative lossy sources copied unchanged as companions; F-002), `replayGain` (`off`/`track`/`album`; measured
gain tags differing from the source are non-fatal `Normalized`, K-091) and `maxArtworkSize` (0 keeps original artwork); a
resized embedded picture is a non-fatal `Normalized` `picture-payload` entry only when its bytes match the independent
resize of the source image; missing or substituted resizes fail verification (K-125). With cue splitting, `splitCueSheets`
and `counts.splitCueImages` are recorded; each track has a non-fatal `Normalized` `cue-split` entry instead of the
whole-image tag comparison, and a TITLE/TRACKNUMBER readback mismatch is fatal. Resized artwork is still verified.
FLAC reports record `splitCueSheets` and `embedCueSheets` (cue embed stores the CUESHEET tag), the counts
`splitCueImages` and `embeddedCueSheets`, `replayGain` when `Tags.ReplayGain` recomputes it, and `flacOverrides`
(the run's session overrides, exactly as validated) when a CLI `--flac-set` or worker `flac` object was supplied.
Lossy files dropped by `Sources.LossySources: skip` are listed in `skippedAudio`.
For FLAC-to-MP3 conversion, TagLib writes mapped FLAC comments to ID3v2.4 and the audit reads the resulting ID3
properties directly through TagLib, including repeated values and their key spellings; FFmpeg's flattened tag
dictionary is not used for MP3 tag comparison. Unsupported FLAC metadata still requires a verified sidecar or a
selected tag-issue resolution (F-002). MP3 reports add `counts.skippedByTagIssue`, `tagIssueResolutions` (issue key →
chosen action) and `skippedByTagIssue[]`; resolved tags are `Normalized` and discarded FLAC-only blocks `SourceOnly`.
On failure the report is still written and, if this run created the library folder, the folder is renamed
`ERROR_<AUDIO|PRESERVATION|COPY|IO>_<name>` or `INCOMPLETE_<name>`. If the rename is not possible (for example,
because the prefixed name exceeds the Windows component-length limit), the report and marker remain at the original
output path and the failure is logged. Expected generated encoder/vendor normalization is detailed in the per-request
session log rather than repeated as a console warning. Unchanged tag-key aliases and already-selected tag fixes
are file-only warnings; the audit still records all such differences (F-010).
If a source tree contains internal conversion temporary files, preparation fails before creating output, with
guidance to review the recovery artifacts outside the source tree (F-001). Existing artifacts are left untouched;
no new audit or failure folder is created for this preflight failure.
Paused job audits are reusable only when resuming the job that owns the matching output marker; the source/output
roots, target and profile must still match.
An existing output marker blocks retries even with overwrite. The error names its full path, distinguishes it from
source-state artifacts, and suggests waiting for an active conversion or using a different output root. After all
conversions stop, users may inspect and manually archive/remove the affected output library folder; the application
never clears the marker or deletes partial work automatically. CLI/menu show this guidance directly, and worker
clients receive it as typed failure details (F-012).
Missing, mismatched or incapable encoder selections also fail before output creation, without a new audit/marker
or failure folder (F-013). Failures after encoding begins retain the normal audit and failure-marking behaviour.

## Entry points
- `conversion/FolderConvert.cpp#FolderConvert::ExecuteConversion` (marker, finish, rename), `conversion/FolderConvert.cpp#writeAudit`
- `metadata/PreservationAudit.cpp#PreservationAudit::Compare`, `metadata/PreservationAudit.cpp#PreservationAudit::VerifyCopy`

## Design and knowledge
- DESIGN: `AudioLibraryToolkit/DESIGN.md` → Files and schemas (`conversion-audit.json`); Output-directory anchoring; Contracts
  (ownership, reserved names)
- K-029 preservation audit, K-097 failure/pause marking and ownership, K-117 conversion Update manifest trust,
  K-024 sequential stop-on-error,
  K-089 complete folders and skipped unchanged folders, K-088 direct TagLib verification of MP3 tags

## Acceptance checks
- [x] The audit accepts a verified resized cover and rejects a different cover with the same size and descriptors
      (`preservation-audit`).
- [ ] Successful run: report `status: completed`, `errorType: ""`, counts equal plan, no marker.
- [x] Continue mode with one invalid source: report `status: completed-with-errors`, `counts.failed: 1`, the file's
      `errorType` recorded, no marker and no rename.
- [ ] Forced audio failure in a new output folder: folder renamed `ERROR_AUDIO_…`, marker retained, report
      `status: failed`.
- [ ] On Windows, an invalid-audio fixture with a near-limit output-folder name retains the report and marker at the
      original path when adding the failure prefix exceeds the component-length limit.
- [ ] Failure in a pre-existing output folder: folder **not** renamed.
- [ ] Source containing `conversion-audit.json` or `.conversion-in-progress`, in any letter case on Windows or Linux,
      is rejected at plan time before writing output.
- [ ] An output marker produces `conversion-output-incomplete` details with its full path and alternative-output
      guidance; a source marker produces `conversion-source-state` with no output-recovery action. CLI reports the
      same guidance, and both cases leave source and existing output contents unchanged (`worker-protocol`).
- [ ] Recognized `.afc-convert-<pid>-<time>-<n>[.<suffix>]` source files, including nested temporary audio, decoder
      input, metadata and companion files, fail preparation without deleting recovery data or creating a new output.
- [ ] Replacing or renaming an anchored output directory cannot redirect writes into the source library.
- [ ] MP4 container descriptors and default stream tags generated by FFmpeg do not fail preservation of `.m4a` inputs.
- [ ] FLAC reports include copied unsupported audio and skipped unchanged folders, including no-conversion libraries.
- [ ] A copied-file failure does not report unattempted copies as installed.
- [ ] The `preservation-audit` CTest target (`tests/preservation_audit.cpp`) passes.
- [ ] Expected generated-field differences remain present in the audit even when they are not console warnings.
- [ ] Repeated FLAC date comments with sidecars disabled are written to ID3v2.4 and verified by the audit.

## Update manifest
Schema version 2 audits include a `profileFingerprint` and, for installed/up-to-date audio and companions,
source/output size and modification-time snapshots; cue-derived tracks also include the associated cue snapshot.
Update trusts completed or completed-with-errors manifests with matching roots, target and profile; resume also trusts
the paused audit belonging to its validated job marker. The report
records `unverifiedOutputPolicy` when explicitly chosen, counts and relative-path arrays for `unverifiedOutputs`,
`profileMismatches`, and `orphanOutputs`, plus `keptUnverifiedOutputs`. A kept-unverified destination is deliberately
not promoted to trusted state. Orphans are reported but never removed.

## Known limitations
- Snapshot validation uses size and modification time, not content hashes; an edit preserving both can evade
  detection.
- A crash (not a handled error) leaves the marker and temporaries without a report.
