---
id: K-111
kind: decision
title: "Publish catalog imports through SQLite transactions"
area: [AudioLibraryToolkit]
status: active
created: 2026-12-06
reviewed: 2026-12-06
cites:
  - path: AudioLibraryToolkit/src/catalog/CatalogDatabase.cpp
    symbol: "CatalogDatabase::Import"
---

**Fact:** `CatalogDatabase::Import` opens the live SQLite catalog, configures WAL mode with full synchronous durability,
and applies one import inside `BEGIN IMMEDIATE` / `COMMIT`. Any failure during row updates rolls back that
transaction. It does not copy and replace the database file or manually delete SQLite journal sidecars.

**Why it matters:** Copy-and-replace can lose another writer's committed changes and can invalidate readers using
the database or its WAL. SQLite must own its journal files so concurrent readers and recovery retain a consistent view.

**Rejected:** Snapshotting and atomically replacing the whole database was rejected because it is not safe for a
catalog that may have concurrent readers or writers. Manually removing `-wal`, `-shm` or journal files is also rejected.
