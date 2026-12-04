---
id: K-107
kind: trap
title: "Retain job ownership through terminal state cleanup"
area: [AudioLibraryToolkit]
status: active
created: 2026-12-04
reviewed: 2026-12-04
cites:
  - path: AudioLibraryToolkit/src/common/JobJournal.cpp
    symbol: "Jobs::RemoveRecord"
  - path: AudioLibraryToolkit/src/common/JobJournal.cpp
    symbol: "Jobs::JobRun::Finished"
  - path: AudioLibraryToolkit/src/common/JobJournal.cpp
    symbol: "Jobs::JobRun::Abort"
---

**Fact:** Dismissal acquires the job's ownership lock before removing its registry state. Terminal completion removes
the current record while the journal lock remains held; abort records a recoverable failed state instead of deleting
it, and an unavailable output marker does not silently erase the registry record
(`Jobs::RemoveRecord`, `Jobs::JobRun::Finished`, `Jobs::JobRun::Abort`).

**Why it matters:** A resume must not acquire ownership between a state update and its deletion. Recovery evidence
must remain available when finalization cannot safely remove the output marker.
