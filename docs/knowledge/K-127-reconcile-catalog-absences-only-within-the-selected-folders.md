---
id: K-127
kind: decision
title: "Reconcile catalog absences only within the selected folders"
area: [AudioLibraryToolkit]
status: superseded
supersedes: [K-118]
superseded_by: K-130
created: 2026-12-08
reviewed: 2026-12-08
cites:
  - path: AudioLibraryToolkit/src/catalog/CatalogDatabase.cpp
    symbol: "CatalogDatabase::Import"
---

**Fact:** `CatalogDatabase::Import` reconciles only paths inside a completed run's included area. A scoped run
does not probe or change saved rows inside explicitly excluded subtrees. In the included area, verified absence
permits soft removal; intact paths omitted by extraction settings remain stored but excluded from matching.
Unverifiable paths block publication. Both full and scoped publications retain the removal approval threshold.

**Why it matters:** Selecting folders for one action is not a change to the collection's identity or membership.
Treating an explicit exclusion as a deletion or extraction-settings omission would silently change saved results.

**Rejected:** Feeding a narrowed inventory through full reconciliation changes unselected records. Disabling
reconciliation whenever folders are excluded leaves stale rows in the area the user did refresh.
