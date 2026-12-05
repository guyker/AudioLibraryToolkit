---
id: UI-K-009
kind: trap
title: "Keep duplicate result ownership independent of page navigation"
area: [Desktop]
status: active
created: 2026-12-04
reviewed: 2026-12-05
cites:
  - path: apps/desktop/renderer/src/App.tsx
    symbol: App
  - path: apps/desktop/renderer/src/App.tsx
    symbol: prepareDuplicateReport
  - path: apps/desktop/test/duplicate-selection-smoke.mjs
    symbol: exercise
---

**Fact:** `App` invalidates pending/loaded duplicate results using the duplicate catalog and backend connection,
not the active page's input or the next report's output path. `exercise` reproduces a Find that completes while the
Repair page is open and requires the groups to appear when returning to Find duplicates.

**Why it matters:** The shared operation input changes meaning between catalog and audio pages. Using it to clear
Find state silently loses the pending result reader even though the worker succeeds and leaves a valid report on
disk. Changing a future output filename likewise says nothing about whether an already loaded report is usable.
