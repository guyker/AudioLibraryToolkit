---
id: UI-K-005
kind: decision
title: "Keep duplicate auto-selection advisory and profile-based"
area: [Desktop]
status: superseded
supersedes: [UI-K-004]
superseded_by: UI-K-010
created: 2026-12-01
reviewed: 2026-12-02
cites:
  - path: apps/desktop/renderer/src/App.tsx
    symbol: moveSelectedAlbums
  - path: apps/desktop/renderer/src/duplicateAutoSelect.mjs
    symbol: autoSelectDuplicateAlbums
---

**Fact:** After a validated duplicate report is loaded, `autoSelectDuplicateAlbums` may recommend candidates using
the selected profile and report evidence; `App` applies those recommendations only as checkbox pre-selections.
`moveSelectedAlbums` still requires a current selection, keeps at least one album per group, names the destination in
an explicit confirmation and sends the separate `duplicateSelectionAction: "move"` request. The backend remains
authoritative for source-safety checks (toolkit K-083).

**Why it matters:** A recommendation is not move authorization. The user must be able to inspect and change every
selection, and the existing confirmation and backend safeguards must remain in force.

**Rejected:** No pre-selection (does not provide the requested decision support); moving automatically after Find
(could move an edition without user confirmation); relying on profile scores without complete, high-confidence
report evidence (may recommend the wrong edition).
