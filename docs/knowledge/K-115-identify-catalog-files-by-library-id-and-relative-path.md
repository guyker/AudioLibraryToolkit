---
id: K-115
kind: decision
title: "Identify catalog files by library ID and relative path"
area: [AudioLibraryToolkit]
status: active
created: 2026-12-06
reviewed: 2026-12-08
cites:
  - path: AudioLibraryToolkit/src/catalog/CatalogDatabase.cpp
    symbol: "CatalogDatabase::Import"
---

**Fact:** `CatalogDatabase::Import` identifies a file by `(library_id, relative_path)`. The stable configured
`LibraryId` identifies the library independently of its display name or current root; the normalized relative path
identifies each file within that library.

**Why it matters:** Library roots can be relinked and display names can change without turning every track into a new
catalog identity. Relative paths also keep equivalent library layouts distinct across libraries while allowing a
full-run update to refresh the same file row.

**Rejected:** Absolute source paths were rejected as file keys because moving or relinking a library would duplicate
its records. Album-path-only keys were rejected because files can move between albums without changing their
library-level identity.
