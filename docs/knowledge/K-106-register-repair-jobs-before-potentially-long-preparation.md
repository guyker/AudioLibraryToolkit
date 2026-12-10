---
id: K-106
kind: trap
title: "Register repair jobs before potentially long preparation"
area: [AudioLibraryToolkit]
status: active
created: 2026-12-04
reviewed: 2026-12-10
cites:
  - path: AudioLibraryToolkit/src/repair/AudioRepair.cpp
    symbol: "AudioRepair::Prepare"
  - path: tests/audio_library_integration.py
    symbol: "test_job_repair_can_pause_during_preparation_and_resume"
---

**Fact:** Repair creates its persistent marker and registers the job before recursive discovery and file inspection;
preparation polls the pause controller at those boundaries. If a new job fails preparation before execution, the
application abandons its state and removes only the unused marker and newly created empty output directories.
Resume failures preserve the existing job for recovery (`AudioRepair::Prepare`).

**Why it matters:** Registering after inspection makes Pause appear ineffective during large-library preparation.
Leaving failed preflight state behind can block the next repair even though no repair work started.
