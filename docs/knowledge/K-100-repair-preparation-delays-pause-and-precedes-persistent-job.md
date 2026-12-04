---
id: K-100
kind: defect
title: "Repair preparation delays pause and precedes persistent job registration"
area: [AudioLibraryToolkit]
status: fixed
fixed_by: K-106
created: 2026-12-04
reviewed: 2026-12-04
cites:
  - path: AudioLibraryToolkit/src/repair/AudioRepair.cpp
    symbol: "AudioRepair::Prepare"
---

**Fact:** `AudioRepair::Prepare` discovers and inspects the source before `AudioRepair::Execute` starts
the persistent job, and its discovery and inspection loops do not observe pause requests.
A generated-fixture worker reproduction acknowledged item-scope pause during discovery but still inspected
all 600 files before creating the job and reporting paused.

**Why it matters:** The UI can remain at "Pausing" through a long preparation phase, and termination before
execution leaves no persistent repair job to offer on restart. A responsive preparation boundary must be
covered by job registration and pause polling rather than only the installation loop.
