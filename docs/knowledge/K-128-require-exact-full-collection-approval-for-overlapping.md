---
id: K-128
kind: decision
title: "Require exact full-collection approval for overlapping catalog replacement"
area: [AudioLibraryToolkit]
status: superseded
superseded_by: K-129
created: 2026-12-09
reviewed: 2026-12-09
cites:
  - path: AudioLibraryToolkit/src/catalog/CatalogDatabase.cpp
    symbol: "CatalogDatabase::Import"
  - path: AudioLibraryToolkit/DESIGN.md
    symbol: "Shared SQLite catalog"
---

**Fact:** `CatalogDatabase::Import` permits overlapping saved collections to be replaced only when the approved
library IDs and generations exactly match the live conflict set. Replacement requires a full-root scan with no
folder exclusions and rereads all files; deletion of the old collections and publication of the new one share a
single transaction after a validated backup is created.

**Why it matters:** Overlapping roots can describe different partial views of the same files. Merging can retain
stale or out-of-root rows, while a scoped scan cannot safely claim ownership of the complete replacement. Binding
approval to current generations prevents a stale inventory or unrelated root from authorizing data loss.

**Rejected:** Merging old and new collections was rejected because it cannot distinguish stale rows from rows
intentionally outside the new root. Scoped replacement was rejected because it could delete records that were not
rescanned. Blanket overlap permission was rejected because it would allow unreviewed collections to be removed.
