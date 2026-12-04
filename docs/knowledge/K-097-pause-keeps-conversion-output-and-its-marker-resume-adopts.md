---
id: K-097
kind: decision
title: "Pause keeps conversion output and its marker; resume adopts them using the marker's job journal"
area: [AudioLibraryToolkit]
status: active
supersedes: [K-030]
created: 2026-12-03
reviewed: 2026-12-04
cites:
  - path: AudioLibraryToolkit/src/conversion/FolderConvert.cpp
    symbol: FolderConvert.ExecuteConversion
  - path: AudioLibraryToolkit/src/common/JobJournal.cpp
    symbol: Jobs.JobRun
  - path: AudioLibraryToolkit/src/app/ApplicationServices.cpp
    symbol: resumeJob
---

**Fact:** Executed convert, repair and scan runs are persistent jobs. A per-user registry (`Jobs::StateDirectory`,
`jobs/<id>/job.json`) lists them for discovery. A convert or repair run's crash-safe state lives inside its own
in-progress marker (`.conversion-in-progress` / `.repair-in-progress`): `run.json` (job identity), the CRC-protected
append-only `journal.jsonl` and the OS `lock`. A scan has no output marker, so its journal and checkpoint stay in the
registry directory. Nothing is written to a source library. Failures keep the
earlier rules: only output library folders created by the run are renamed (`ERROR_<type>_` or `INCOMPLETE_`, numeric
suffix on collision), pre-existing folders are never renamed, and the `.conversion-in-progress` marker remains until
planned outputs and the final report are complete. A paused conversion (user pause, low disk space or unreachable
output) is not a failure. `ExecuteConversion` writes a `paused` audit, keeps installed outputs and the
`.conversion-in-progress` marker, does not rename the folder and returns exit code 3. A resumed run of the same job
adopts the existing marker only when its `run.json` names that job, takes the marker's lock before discarding
abandoned temporaries, and keeps items that are journaled as installed and still match. The item active at the stop
is redone. Without a matching resumable job, an existing marker still blocks reuse. On success the job files are
removed before the empty marker. Scans publish nothing until complete, and paused or interrupted scans
reuse checkpointed batches. Resume refuses a changed output-shaping configuration fingerprint unless changes are
explicitly accepted.

**Why it matters:** Users stop long library runs on purpose or lose them to crashes. Pausing and resuming without
redoing hours of encoding, and without deleting or mislabelling verified output, depends on the marker surviving and
on the journal proving which outputs are complete. Keeping the journal inside the marker binds the proof to the
output it describes: it moves, survives or disappears with that output, so a registry entry cannot vouch for a
different or rebuilt output. Adopting a marker without a matching job identity would silently merge unrelated or
different-setting runs.

**Rejected:** Renaming paused output to `INCOMPLETE_` would make it unresumable and hide completed work. Keeping the
journal and lock only in the per-user directory was rejected: the proof would be detached from the output, and
another user or machine could not see that a marker is owned. Files loose in the output library folder would be
mistaken for library content; the reserved marker directory is already excluded from planning and removed on
completion. Inside the source library they would break the read-only rule (K-083). Resuming mid-file was rejected:
encoders cannot checkpoint, so the active item is redone instead. Inferring progress only from existing output files
was rejected because it cannot distinguish a verified install from a truncated or different-setting file.
