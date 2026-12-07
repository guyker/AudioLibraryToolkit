---
id: K-113
kind: decision
title: "Reconcile each catalog from a complete committed run"
area: [AudioLibraryToolkit]
status: superseded
supersedes: [K-040]
superseded_by: K-118
created: 2026-12-06
reviewed: 2026-12-06
cites:
  - path: AudioLibraryToolkit/src/catalog/CatalogDatabase.cpp
    symbol: "CatalogDatabase::Import"
---

**Fact:** `CatalogDatabase::Import` accepts a complete full-library snapshot and publishes it in one SQLite
transaction. After recording the run's albums and files, it soft-removes previously current records not present in the
snapshot; failed publications roll back and do not reconcile the library.

**Why it matters:** Duplicate matching reads current catalog rows, so records absent from a successful full run must stop
appearing as current without erasing their history. Keeping publication and reconciliation in the same transaction
prevents readers from seeing a partially replaced library.

**Rejected:** Partial album imports were rejected for the primary catalog because they cannot reliably distinguish a
temporarily omitted album from one removed from the source library. Hard-deleting absent records was rejected because
it would discard useful history and audit context.
