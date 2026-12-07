---
id: UI-K-010
kind: decision
title: "Keep duplicate review copy-only"
area: [Desktop]
status: active
supersedes: [UI-K-005]
created: 2026-12-06
reviewed: 2026-12-06
cites:
  - path: apps/desktop/renderer/src/App.tsx
    symbol: copySelectedAlbumsForReview
  - path: apps/desktop/renderer/src/duplicateReview.mjs
    symbol: duplicateCopyParameters
  - path: apps/desktop/renderer/src/duplicateAutoSelect.mjs
    symbol: autoSelectDuplicateAlbums
---

**Fact:** Duplicate review has two distinct steps. `duplicateCopyParameters` sends the user-selected report albums with
`duplicateSelectionAction: "copy"` after `copySelectedAlbumsForReview` displays an explicit confirmation; copied
albums are placed under the configured output's `quarantine` folder. Find still produces the comparison report without
copying albums. `autoSelectDuplicateAlbums` provides advisory preselection only; it does not authorize or start a copy.
The Desktop does not offer a duplicate action that moves or deletes source albums.

**Why it matters:** Duplicate reports and profile recommendations are review aids, not permission to change source
libraries. Keeping the action copy-only and separately confirmed preserves the originals while still allowing selected
editions to be reviewed outside the library.

**Rejected:** Moving or deleting selected source albums (violates the copy-only review contract); copying automatically
after Find or directly from profile recommendations (would turn analysis into an unconfirmed action).
