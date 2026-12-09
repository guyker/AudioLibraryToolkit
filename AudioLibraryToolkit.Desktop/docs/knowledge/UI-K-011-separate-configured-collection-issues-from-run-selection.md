---
id: UI-K-011
kind: decision
title: "Separate configured collection issues from run selection"
area: [Desktop]
status: active
created: 2026-12-09
reviewed: 2026-12-09
cites:
  - path: apps/desktop/renderer/src/App.tsx
    symbol: App
  - path: apps/desktop/renderer/src/LibraryEditor.tsx
    symbol: LibraryEditor
---

**Fact:** `App` applies overlap refusal to the current run's selections, seeded from enabled Settings entries.
At startup only conflicting enabled groups are unchecked; disabled definitions and missing unselected sources do
not block unrelated selections. `LibraryEditor` reports configured overlaps and unavailable paths separately from
run-selection warnings, saved-database replacement notices and execution failures. Neither check rewrites Settings.

**Why it matters:** Users intentionally keep alternate parent/child collections in Settings and enable just one.
Treating every saved definition as selected defeats that workflow and makes unrelated missing folders look like
failures of the current operation.

**Rejected:** Unchecking every configured overlap discards valid enabled defaults. Automatically changing Settings
would persist a temporary safety decision; treating configuration notices as execution failures misstates what ran.
