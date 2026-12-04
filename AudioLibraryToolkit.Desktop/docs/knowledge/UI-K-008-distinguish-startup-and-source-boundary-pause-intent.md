---
id: UI-K-008
kind: trap
title: "Distinguish startup and source-boundary pause intent"
area: ["Worker Client"]
status: active
supersedes: [UI-K-007]
created: 2026-12-04
reviewed: 2026-12-04
cites:
  - path: apps/desktop/desktop/main.mjs
    symbol: "operation:pause"
  - path: apps/desktop/desktop/source-batch.mjs
    symbol: runSourceBatch
---

**Fact:** `main.mjs#operation:pause` retains a pause scope when no worker request can accept it yet. Before the first
worker starts, the `started` event sends that scope. At a completed source boundary, `source-batch.mjs#runSourceBatch`
yields to queued IPC, consumes the pending scope and returns a paused batch without starting the next source. The
unstarted source is not part of the completed worker job.

**Why it matters:** These two gaps have different owners. Blindly forwarding every pending scope to the next
`started` event can start another source after the user asked to pause; dropping every pending scope can lose a
request made before the first worker exists. An unstarted source must be run again rather than implied to be
resumable from the prior job.
