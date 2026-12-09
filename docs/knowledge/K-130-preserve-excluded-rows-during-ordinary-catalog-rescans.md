---
id: K-130
kind: decision
title: "Preserve excluded rows during ordinary catalog rescans"
area: [AudioLibraryToolkit]
status: active
supersedes: [K-127]
created: 2026-12-09
reviewed: 2026-12-09
cites:
  - path: AudioLibraryToolkit/src/catalog/CatalogDatabase.cpp
    symbol: "CatalogDatabase::Import"
---

**Fact:** An ordinary scoped `CatalogDatabase::Import` reconciles only paths inside the completed run's included
area and leaves the same collection's excluded rows unchanged. Included verified absences can be soft-removed;
unverifiable paths block publication, and removal approval thresholds still apply. In contrast, an explicitly
approved replacement deletes the entire old collection even when its rows lie outside the new scope (K-129).

**Why it matters:** Changing folder selection alone must not silently erase the current collection's data.
Replacement is a separate, explicitly confirmed change of ownership with a backup.

**Rejected:** Treating unchecked folders as deletions would silently remove saved results. Disabling reconciliation
for every scoped scan would retain stale rows even inside the area the user refreshed.
