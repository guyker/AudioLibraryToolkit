---
id: K-129
kind: decision
title: "Replace overlapping catalogs using the selected folder scope"
area: [AudioLibraryToolkit]
status: active
supersedes: [K-128]
created: 2026-12-09
reviewed: 2026-12-09
cites:
  - path: AudioLibraryToolkit/src/catalog/CatalogDatabase.cpp
    symbol: "CatalogDatabase::Import"
  - path: AudioLibraryToolkit/DESIGN.md
    symbol: "Shared SQLite catalog"
---

**Fact:** `CatalogDatabase::Import` replaces exactly the approved overlapping collection generations after a
validated backup. It deletes their entire catalog data in the same transaction that publishes the new collection,
while the replacement scan respects the new collection's folder exclusions and rereads included files.

**Why it matters:** Folder selection must govern what the user scans, but excluded records from an old collection
cannot safely remain under its overlapping root. The confirmation must disclose their removal, and the backup preserves
recovery; no per-album ownership transfer or merging is implied.

**Rejected:** Full-root replacement overrides the user's folder choices. Merging or retaining excluded old rows would
require partial ownership and could leave duplicate or stale records.
