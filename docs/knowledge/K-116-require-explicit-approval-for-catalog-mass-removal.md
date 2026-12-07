---
id: K-116
kind: decision
title: "Require explicit approval for catalog mass removal"
area: [AudioLibraryToolkit]
status: superseded
superseded_by: K-121
created: 2026-12-06
reviewed: 2026-12-07
cites:
  - path: AudioLibraryToolkit/src/catalog/CatalogDatabase.cpp
    symbol: "CatalogDatabase::Import"
  - path: AudioLibraryToolkit/src/app/AudioLibraryToolkitMain.cpp
    symbol: CatalogConfiguredLibraries
---

**Fact:** `CatalogConfiguredLibraries` previews removals after a successful full scan and requires exact `REMOVE` after
the normal `RUN` confirmation when removals exceed 20% of currently present files or exceed 500 files. Noninteractive
CLI and worker imports default to refusing that threshold unless explicitly authorized; `CatalogDatabase::Import`
recounts current and absent files inside its publication transaction and rolls back an unauthorized reconciliation.
CLI/worker JSON imports also require the complete scan manifest and a reachable, listable source root.

**Why it matters:** An unavailable or incomplete source scan can look like mass deletion, hiding catalog rows used by
duplicate review. Explicit consent prevents a single bad inventory from silently removing a large part of that library.

**Rejected:** Automatic reconciliation at every deletion scale was rejected because an incomplete or unreachable input
could invalidate the current catalog. Noninteractive implicit consent was rejected because it cannot present the menu's
removal preview or obtain a deliberate user acknowledgment.
