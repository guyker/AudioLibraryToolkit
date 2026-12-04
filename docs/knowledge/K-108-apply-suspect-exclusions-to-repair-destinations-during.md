---
id: K-108
kind: trap
title: "Apply suspect exclusions to repair destinations during planning"
area: [AudioLibraryToolkit]
status: active
created: 2026-12-04
reviewed: 2026-12-04
cites:
  - path: AudioLibraryToolkit/src/repair/AudioRepair.cpp
    symbol: "AudioRepair::Prepare"
---

**Fact:** Repair planning checks the persisted suspect keys against each output-relative target before adding the
source to inspection or execution candidates. Excluded files are recorded as `job.suspect` findings rather than
silently treated as repaired (`AudioRepair::Prepare`).

**Why it matters:** A resume option is only effective if the planner applies the same stable identity used by the
journal. Otherwise a file that repeatedly stops the process is selected again despite the user's exclusion.
