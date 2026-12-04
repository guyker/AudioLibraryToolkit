---
id: K-103
kind: defect
title: "Repair resume ignores requested suspect exclusion"
area: [AudioLibraryToolkit]
status: fixed
fixed_by: K-108
created: 2026-12-04
reviewed: 2026-12-04
cites:
  - path: AudioLibraryToolkit/src/repair/AudioRepair.cpp
    symbol: "AudioRepair::Prepare"
  - path: AudioLibraryToolkit/src/app/ApplicationServices.cpp
    symbol: resumeJob
---

**Fact:** `resumeJob` binds the public `skipSuspect` request to `JobBinding::skipSuspects` for repair as well
as conversion. Repair records started items but neither preparation nor execution applies that exclusion;
only conversion planning consumes it. This finding is source-traced, not a repeated-crash reproduction.

**Why it matters:** Selecting the offered suspect-skipping recovery action can immediately revisit the same
repair item that repeatedly terminated the application. Repair must exclude recorded suspects at planning
and reflect the skipped failures, or explicitly reject that unsupported recovery option instead of ignoring it.
