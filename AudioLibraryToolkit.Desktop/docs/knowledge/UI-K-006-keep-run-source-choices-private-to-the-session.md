---
id: UI-K-006
kind: decision
title: "Keep run-source choices private to the session"
area: [Desktop]
status: active
created: 2026-12-02
reviewed: 2026-12-08
cites:
  - path: apps/desktop/renderer/src/App.tsx
    symbol: App
  - path: apps/desktop/desktop/source-batch.mjs
    symbol: runSourceBatch
---

**Fact:** `App` uses configured enabled states only to seed source checkboxes. Temporary multi-source choices may
include a library disabled in Settings and are never saved back. `runSourceBatch` sends ordinary explicit-input
requests; it does not enable sources by editing configuration.

**Why it matters:** Users need to vary the scope of one operation without changing the defaults used next time the
app opens. Treating configured enabled flags as a permanent eligibility restriction confuses persistent library
management with temporary run scope; silently saving checkbox changes would pollute those defaults.

**Rejected:** Single-source radio/dropdown selection cannot express the requested batch scope. Disabling unchecked
configured libraries prevents legitimate temporary inclusion. Saving run selections requires an unrelated
configuration write and changes future behavior without the Settings save action.
