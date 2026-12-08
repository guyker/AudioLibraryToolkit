---
id: K-109
kind: decision
title: "Keep source libraries read-only in duplicate review"
area: [AudioLibraryToolkit]
status: active
supersedes: [K-083]
created: 2026-12-06
reviewed: 2026-12-08
cites:
  - path: AudioLibraryToolkit/src/duplicates/DuplicateReview.cpp
    symbol: "DuplicateReview::ReviewGroup"
  - path: AudioLibraryToolkit/src/app/WorkerProtocol.cpp
    symbol: makeOptions
---

**Fact:** `DuplicateReview::ReviewGroup` only writes confirmed, verified copies under the output quarantine and
revalidates the source inventory; it has no source-removal path. Worker `makeOptions` rejects the retired
`duplicateSelectionAction` field, so neither `"move"` nor the obsolete `"copy"` value can reach duplicate execution.

**Why it matters:** Library files are authoritative user data and must remain unchanged across every toolkit request.
Keeping duplicate review copy-only prevents a future worker or client change from silently reintroducing source deletion.

**Rejected:** Copy-then-remove was rejected even after output verification because duplicate matching is advisory and
the user may want both editions. Retaining a worker-only move option was rejected because no interface should make
source deletion reachable; users may delete originals themselves after reviewing a copy.
