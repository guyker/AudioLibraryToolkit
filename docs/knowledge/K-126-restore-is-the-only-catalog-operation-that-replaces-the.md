---
id: K-126
kind: decision
title: "Restore is the only catalog operation that replaces the database file"
area: [AudioLibraryToolkit]
status: active
created: 2026-12-08
reviewed: 2026-12-08
cites:
  - path: AudioLibraryToolkit/src/catalog/CatalogDatabase.cpp
    symbol: "CatalogDatabase::RestoreFromBackup"
---

**Fact:** Worker `restoreDatabase` (`CatalogDatabase::RestoreFromBackup`) is a deliberate, user-requested exception to K-111. The worker first saves a validated safety backup of the live database. The backend validates the chosen backup, stages a copy beside the live file, checkpoints WAL and switches the live database to `journal_mode=DELETE` through SQLite (which fails if another connection holds it), refuses if any `-wal`/`-shm`/`-journal` sidecar remains, then renames the staged copy over the live file and validates it. It never deletes sidecars itself and refuses while catalog jobs are registered.

**Why it matters:** Restoring necessarily discards the current contents, so row-level transactions cannot express it; the exclusive journal-mode switch and sidecar check are what keep the K-111 risks (lost concurrent writes, invalidated readers) from applying. Removing them, or reusing this path for imports, reintroduces those risks.

**Rejected:** Copying backup rows into the live database inside a transaction (schema-version and generation drift, slow, partial semantics); SQLite online backup API into the live file (still overwrites concurrent readers' view without an explicit exclusivity gate); deleting journal sidecars before replacing (violates K-111).
