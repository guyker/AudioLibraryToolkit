---
id: UI-K-012
kind: defect
title: "Unfinished work hides paused jobs while output storage is unavailable"
area: [Desktop]
status: fixed
created: 2026-12-09
reviewed: 2026-12-09
cites:
  - path: apps/desktop/desktop/main.mjs
    symbol: runUnfinishedWorkOperation
---

**Fact:** `runUnfinishedWorkOperation` requests `listUnfinishedWork` without the public `includeStale` option.
In an isolated generated-file reproduction, moving a paused conversion's output out of reach made the default
listing empty while `includeStale: true` retained the same job as `stale`; restoring the output made it `paused`
again. The Desktop panel therefore hides recovery information when output storage is temporarily unavailable.
Discovery runs at startup and after operations or connection changes, but has no user-triggered refresh.

**Why it matters:** An external or mapped output drive may become available after startup. The saved job can then
appear only after a later refresh, making recovery look lost or dependent on starting another action. Listing
unavailable jobs, distinguishing availability from resumability, and allowing refresh must not bypass backend
resume validation or remove output markers.
