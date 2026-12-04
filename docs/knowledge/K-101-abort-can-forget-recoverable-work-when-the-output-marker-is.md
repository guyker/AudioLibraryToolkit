---
id: K-101
kind: defect
title: "Abort can forget recoverable work when the output marker is unavailable"
area: [AudioLibraryToolkit]
status: fixed
fixed_by: K-107
created: 2026-12-04
reviewed: 2026-12-04
cites:
  - path: AudioLibraryToolkit/src/common/JobJournal.cpp
    symbol: "Jobs::JobRun::Abort"
---

**Fact:** The code path in `Jobs::JobRun::Abort` treats an unavailable output marker as abandonment and
calls `Finished("abandoned")`, which removes the registry record. An output disconnect during an exception
or early exit can therefore remove the recovery listing even though the marker and installed files remain
on the disconnected volume. This finding is source-traced, not a physical-disconnect reproduction.

**Why it matters:** Temporarily inaccessible output is not evidence that recoverable work was discarded.
Aborted jobs must retain their registry record until an explicit disposition or a verified terminal
transition; otherwise reconnecting the volume does not restore the normal resume workflow.
