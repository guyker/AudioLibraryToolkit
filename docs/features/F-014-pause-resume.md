# F-014: Pause, resume and recovery of library work

Status: experimental

## Behaviour
Every executed (non-preview) convert, repair, catalog and scan run is a persistent **job**. A job id is printed at start
(`Job <id>: if this run is paused or interrupted, continue with: AudioLibraryToolkit resume <id>`). Nothing is
written to source libraries. Job state has two parts:

- A per-user **registry** lists jobs for discovery: `%LOCALAPPDATA%\AudioLibraryToolkit\jobs\<id>\job.json` on
  Windows, `$XDG_STATE_HOME/AudioLibraryToolkit/jobs/<id>` (default `~/.local/state/...`) elsewhere, or under
  `AUDIOLIBRARYTOOLKIT_STATE_DIR` when set.
- The **crash-safe journal** of a convert or repair run lives in its output's in-progress marker
  (`.conversion-in-progress` / `.repair-in-progress`): `run.json` (job identity), the append-only `journal.jsonl` of
  installed and failed items (CRC per line) and the `lock`. They are removed with the marker when the run completes.
  A scan has no output marker, so its journal and batch checkpoint stay in the registry directory.

- **Pause.** In the CLI and menu, Ctrl+C during a job pauses instead of exiting: the first press finishes the album or
  folder in progress, the second only the files already being processed, the third exits immediately (the job remains
  resumable). The desktop client offers one *Pause* button; **Settings > Library work > Pause policy** saves
  album (default) or track scope for new and resumed operations. A paused run ends with exit code
  3 (worker status `paused`); its completed outputs and the conversion in-progress marker remain, and nothing is
  renamed. A paused scan publishes nothing; completed tracks are journaled and finished batches checkpointed.
  Resume reuses unchanged tracks at the requested scan tier, including those from a partially processed album.
  A paused catalog job retains its source and database/library reservation and does not publish SQLite. Resume
  retains the original generation, rejects stale publication and reuses the run ID if SQLite already committed.
  Resuming through Unfinished work can still ask for `REMOVE` before a mass removal.
  Scan jobs are registered before folder discovery; pause is checked between entries in the combined folder/track
  inventory walk, metadata reads and decode claims. Pausing during discovery publishes nothing; resume repeats
  the inventory walk, then reuses valid checkpointed track records. Resume progress uses the original
  operation's stage weights.
- **Resume progress continues the original task.** A worker resume starts its overall estimate from the share of
  items the saved job record already completed (scaled to the per-item stage budget), so a resumed job never appears
  to restart at 0%. Conversion and repair item counters include files verified by earlier sessions in both the
  completed count and the original total; their ETA uses only this session's rate. Repeated discovery, planning
  and inventory work does not move the estimate backwards.
  Restoring saved records reports progress before discovery. Journal records are restored in one pass without
  constructing and reparsing another JSON copy of every track; older batch checkpoints remain compatible.
- **Automatic pause.** Before claiming each item the run pauses when the output folder is unreachable (drive removed)
  or its drive has less than 1 GiB free (`output-unavailable` / `low-disk-space`). Convert and catalog runs given an
  error limit (`--max-errors`/`maxErrors` with continue-on-error) pause with `error-limit` after that many failures.
  Job-state write failures also stop new work and log the cause (`job-state-write-failed`); initial persistence
  failure refuses to start media work rather than running without recoverable state.
- **Abnormal stop.** A crash, kill or power loss leaves the job `interrupted`, detected by the job's lock not being held.
- **Indication.** The interactive menu lists unfinished work at start and offers *More tools → Unfinished work*.
  `AudioLibraryToolkit jobs list [--all] [--json]` lists it in the CLI, and the desktop client shows an
  *Unfinished work* panel. Each entry shows its status (`paused`, `interrupted`, `failed`, `failed-items`, `running`,
  `stale`), progress, output, last update and the item that will be redone first.
  A completed catalog run removes older `failed` or `failed-items` catalog jobs for the same database and library,
  for example a run refused by the mass-removal safeguard and then rerun with authorization.
  Listing or dismissing a gracefully paused job does not reread its track journal; saved-job discovery is
  separate from restoring its progress. Interrupted jobs with repeated stops still inspect session evidence
  for suspect files.
- **Resume.** `AudioLibraryToolkit resume <id>` (menu *More tools → Unfinished work*, desktop *Resume*) replays the original request. Items
  whose installation is journaled and whose output still matches are kept. The item that was active when the job
  stopped is processed again, so at most one item per active worker is redone. Resume refuses a changed
  output-shaping configuration unless `--accept-changes` is given, refuses a marker whose `run.json` names another
  job, and refuses a job whose output lost its in-progress marker (`stale`). `--jobs` overrides parallelism for the
  resumed session. Worker `resume` can likewise replace a convert or catalog job's error policy
  (`continueOnError`/`maxErrors`, feature `jobs.resume-error-policy.v1`) for that session only; the saved request
  keeps the original policy. The desktop asks before applying a page policy that differs from the job's.
  Catalog resume does not accept extraction-setting changes. Restore the original settings to resume, or
  dismiss the job before starting over. New catalog fingerprints exclude encoder settings; an older job
  first needs to match its original fingerprint before it can switch to the narrower check.
- **Poison items.** Items that were active when two consecutive sessions stopped abnormally are listed as suspects.
  `--skip-suspect` (menu `SKIP`, desktop *Resume, skip problem files*) sets them aside.
- **Retry failed only.** `jobs retry <id>` (menu `RETRY`, desktop *Retry failed files*) reruns only the failed items of
  a job that finished with failed files, in update mode. The job record keeps the failed output-relative destination
  identities; retry forces those destinations through conversion/replacement rather than letting update timestamps
  skip them. A paused or interrupted retry retains its restricted target set. Older records without destination
  identities are retained and fail safely instead of retrying the whole library.
- **Dismiss.** `jobs dismiss <id>` forgets the registry entry only; partial output and its marker (with the job files
  inside it) are left untouched.
- **Sleep prevention.** On Windows the system is kept awake while a job runs; the desktop client also blocks app
  suspension while any operation runs.

## Entry points
- CLI `resume`, `jobs list|dismiss|retry` → `AudioLibraryToolkit/src/app/CommandLine.cpp#ParseCommandLine`,
  `AudioLibraryToolkit/src/app/ApplicationServices.cpp#resumeJob`
- Menu start banner and More tools → `AudioLibraryToolkit/src/app/AudioLibraryToolkitMain.cpp#ShowUnfinishedWorkBanner`,
  `#ManageUnfinishedWork`
- Worker control line, `job`/`pauseRequested` events and unfinished-work operations →
  `AudioLibraryToolkit/src/app/WorkerProtocol.cpp`; [worker protocol](../api/worker-protocol-v1.md#pause-and-unfinished-work)
- Job state, journal, pause controller → `AudioLibraryToolkit/src/common/JobJournal.cpp`
- Item skipping and pause points → `conversion/FolderConvert.cpp#ExecuteConversion`, `repair/AudioRepair.cpp`,
  `app/AudioLibraryToolkitMain.cpp#ScanFolderAndCreateJSON`,
  `catalog/AlbumCollection.cpp#AlbumCollection::LoadAlbumsCo` and `#AlbumCollection::ImportMetadata`

## Design and knowledge
- DESIGN: `AudioLibraryToolkit/DESIGN.md` → Persistent jobs (pause/resume)
- K-097 (pause preserves verified output and its job journal); K-109 (source libraries read-only)

## Acceptance checks
- [ ] `ctest --preset windows-debug` passes, including `test_job_*` in `tests/audio_library_integration.py`.
- [ ] A conversion paused by a worker control line completes with `status: "paused"`, exit code 3 and a `jobId`;
      `jobs list --json` shows it `paused`; `resume` finishes it with outputs identical to an uninterrupted run and the
      source tree hashes unchanged.
- [ ] A killed conversion is listed as `interrupted`; resume redoes only the item that was active and keeps the rest.
- [ ] Resume after changing an output-shaping setting fails unless `--accept-changes` is given.
- [ ] A job paused by its error limit and resumed through the worker with `continueOnError: true` runs to completion
      with recorded failed files; the saved request still carries the original `maxErrors`.
- [ ] A paused scan leaves the previous catalog JSON byte-for-byte unchanged until the resumed scan completes.
- [ ] With the default batch threshold (1000), a scan paused while reading/decoding stops before unclaimed tracks;
      album scope finishes the active album. Repeated pause/resume publishes every track exactly once.
- [ ] A scan paused during folder discovery is listed as resumable, stops before completing the folder walk, and
      resumes to a complete catalog; scan resume progress retains the scan stage weights.
- [ ] A torn journal tail followed by another interruption preserves the new session and still resumes.
- [ ] Resume rebuilds a corrupted required metadata sidecar instead of accepting it as a verified installed item.
- [ ] Retry replaces a failed destination even when an existing file is newer than its source; only recorded failed
      targets are retried, and the recovery record remains until the replacement run completes.
- [ ] Repair can pause at preparation start, persists an unfinished job and marker, then resumes to the complete
      repaired output.
- [ ] A gracefully paused job with a large track journal can be listed and dismissed without replaying that
      journal; two consecutive abnormal stops still report suspect files.
- [ ] Streaming scan-journal restoration keeps the latest track version, rejects bad-CRC/torn entries, and
      preserves session/interruption evidence without retaining serialized scan records (`job-journal` CTest).
- [ ] A worker resume of a job saved at 60% starts its overall estimate near 60% of the item-stage budget, not 0%;
      resumed conversion/repair counters show the original total (`run-logging` CTest covers the estimate).

## Known limitations
- Catalog extraction is resumable; duplicate detection is not a job and must be rerun after completion.
- When a desktop multi-source batch is paused, later sources are not started and are not part of the job; rerun them
  after resuming.
- An item is redone rather than resumed mid-file; long single files restart from the beginning.
- A resumed scan repeats the combined folder/track inventory walk; it reuses valid saved metadata/decode records
  rather than repeating their work.
- Journal flushing protects against process termination; sudden power loss may also lose device/OS write-cache data.
- If a failed conversion renamed its output folder (`ERROR_*`/`INCOMPLETE_`), the job becomes `stale` and cannot resume.
