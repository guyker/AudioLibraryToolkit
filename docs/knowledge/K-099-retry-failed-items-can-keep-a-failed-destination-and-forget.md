---
id: K-099
kind: defect
title: "Retry failed items can keep a failed destination and forget the job"
area: [AudioLibraryToolkit]
status: fixed
fixed_by: K-105
created: 2026-12-04
reviewed: 2026-12-04
cites:
  - path: AudioLibraryToolkit/src/app/ApplicationServices.cpp
    symbol: manageJobs
---

**Fact:** `manageJobs` implements failed-file retry as a new update-mode conversion and removes the failed job
record before that conversion starts. It does not force the recorded failed destinations to run again.
A generated-fixture reproduction used a corrupt FLAC source and a newer pre-existing invalid MP3 destination:
the overwrite/continue-on-error run recorded failure, but retry returned success, kept the invalid destination
as up to date, and removed the only failed-job entry.

**Why it matters:** The advertised retry can report recovery without retrying the failed work, and an unsuccessful
replacement run can lose the user's recovery entry. Retry needs an explicit failed-item selection that bypasses
mtime-only skipping; retain the old record until a replacement job has been persisted.
