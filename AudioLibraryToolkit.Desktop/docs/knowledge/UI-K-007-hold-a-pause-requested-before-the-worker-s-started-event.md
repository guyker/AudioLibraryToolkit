---
id: UI-K-007
kind: trap
title: "Hold a pause requested before the worker's started event and send it on started"
area: ["Worker Client"]
status: superseded
superseded_by: UI-K-008
created: 2026-12-03
reviewed: 2026-12-03
cites:
  - path: apps/desktop/desktop/main.mjs
    symbol: "operation:pause"
---

**Fact:** The worker accepts a pause control line only for a request it already knows. A control line for an unknown
request emits `error` and does not affect the run (`docs/api/worker-protocol-v1.md`, "Pause and unfinished work").
A desktop batch also has gaps between sources when no worker request exists. So `operation:pause` in `main.mjs` sends
through `WorkerRunControl.pause` when possible; otherwise it stores `pendingScope` on the run state. The worker-event
handler sends the stored scope when the next `started` event arrives. The worker-client test "sends a pause control
line for the running request and keeps the paused job id" covers the control round-trip.

**Why it matters:** If the pause is written immediately, a click just after Start or between batch sources is
rejected or lost. The run then continues to completion although the UI showed "Pausing…". Do not "simplify" by
sending the control line directly from the IPC handler.
