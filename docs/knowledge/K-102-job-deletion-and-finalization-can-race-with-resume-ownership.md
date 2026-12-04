---
id: K-102
kind: defect
title: "Job deletion and finalization can race with resume ownership"
area: [AudioLibraryToolkit]
status: fixed
fixed_by: K-107
created: 2026-12-04
reviewed: 2026-12-04
cites:
  - path: AudioLibraryToolkit/src/common/JobJournal.cpp
    symbol: "Jobs::JobRun::Finished"
---

**Fact:** `Jobs::RemoveRecord` releases its ownership probe before deleting the registry.
`Jobs::JobRun::ReleaseMarker` releases ownership before removing marker identity and journal files, and
`Jobs::JobRun::Finished` releases ownership before saving a failed terminal record.
Another process can acquire the same job between these steps, after which the former owner can remove
or overwrite its recovery state. This finding is source-traced; the cross-process race was not reproduced.

**Why it matters:** The single-owner guarantee must cover state transitions, not only item execution.
Deletion and finalization must retain exclusive ownership through their last state write or removal,
with marker identity revalidated after acquiring ownership, to avoid damaging a newly resumed session.
