---
id: UI-K-004
kind: decision
title: "Move confirmed duplicate selections out of the library"
area: [Desktop]
status: superseded
supersedes: [UI-K-001, UI-K-002]
superseded_by: UI-K-005
created: 2026-11-30
reviewed: 2026-11-30
cites:
  - path: apps/desktop/renderer/src/App.tsx
    symbol: moveSelectedAlbums
  - path: apps/desktop/renderer/src/duplicateReview.mjs
    symbol: duplicateMoveParameters
  - path: apps/desktop/renderer/src/duplicateReview.mjs
    symbol: duplicateFindParameters
  - path: apps/desktop/desktop/album-folders.mjs
    symbol: createAlbumFolderGate
---

**Fact:** Duplicate review is two steps. **Find duplicate albums** sends no `duplicateQuarantinePaths`
(`duplicateFindParameters`), so it only writes a report; the report stays visible afterwards, and each album of the
latest validated report can be opened in the file manager (`createAlbumFolderGate`). Removing editions is a separate
request: `moveSelectedAlbums` requires a non-empty, user-selected album list, at least one unmarked album per group and
a confirmation dialog naming `<output-root>/removed-duplicates`, then sends `duplicateSelectionAction: "move"`
(`duplicateMoveParameters`). The user requires this to be the only Desktop action that changes a source library; the
backend copies and verifies before removing and is authoritative (toolkit K-083). No default selection or automatic
preferred-edition choice is made. A backend without `duplicates.move.v1` only copies, and the result says so.

**Why it matters:** Duplicate candidates are not authorization to remove an edition. Re-sending stale checkbox
selections from Find, or a combined find-and-move action, could remove albums unprompted; claiming a move against an
older backend would tell the user originals were removed when they were not.

**Rejected:** Blanket group approval or automatic quality ranking (can remove the album the user intended to keep).
Copy-only quarantine with manual deletion (the previous design, superseded at the user's request). Deleting in the
Desktop process (bypasses backend verification and source-safety checks). Letting the renderer open any path through
the shell (an arbitrary-path launcher).
