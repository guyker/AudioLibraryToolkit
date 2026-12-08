---
id: K-118
kind: decision
title: "Require filesystem evidence before reconciling catalog removals"
area: [AudioLibraryToolkit]
status: superseded
supersedes: [K-113]
superseded_by: K-127
created: 2026-12-06
reviewed: 2026-12-06
cites:
  - path: AudioLibraryToolkit/src/catalog/CatalogDatabase.cpp
    symbol: "CatalogDatabase::Import"
---

**Fact:** `CatalogDatabase::Import` reconciles a complete snapshot in the publication transaction. For each
previously cataloged path omitted from the scan, it checks the filesystem: verified absence permits soft removal;
paths still on disk are retained but excluded from current matching. Inaccessible or linked paths block publication.

**Why it matters:** A change in accepted formats or recursion depth can omit intact files without deleting them.
Their catalog history must survive without continuing to nominate them as duplicate candidates.

**Rejected:** Treating every omission as deletion confuses configuration changes with source removal. Keeping
omitted files visible as current makes duplicate search use data outside the chosen scan scope.
