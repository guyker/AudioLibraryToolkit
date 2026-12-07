---
id: K-120
kind: decision
title: "Publish catalog extractions directly to shared SQLite"
area: [AudioLibraryToolkit]
status: active
supersedes: [K-114]
created: 2026-12-07
reviewed: 2026-12-07
cites:
  - path: AudioLibraryToolkit/src/app/AudioLibraryToolkitMain.cpp
    symbol: CatalogConfiguredLibraries
  - path: AudioLibraryToolkit/src/catalog/CatalogDatabase.cpp
    symbol: "CatalogDatabase::Import"
  - path: AudioLibraryToolkit/include/common/OutputLayout.h
    symbol: "OutputLayout::Catalog"
---

**Fact:** `CatalogConfiguredLibraries` extracts each selected library and publishes the complete records to the
shared SQLite catalog through `CatalogDatabase::Import`. Selected JSON and native FLAC archive exports are
installed independently after SQLite publication; an export failure does not roll back committed rows.
`OutputLayout::Catalog` places JSON exports under the configured output root, while the shared database uses its
configured local path or the versioned per-user location. Duplicate matching reads committed SQLite records rather
than JSON export directories.

**Why it matters:** SQLite is the durable query store for library status and duplicate matching, while JSON and
metadata archives are optional, replaceable exports. Treating JSON as a required intermediate import format would
reintroduce a fragile manual dependency and make export storage determine catalog availability.

**Rejected:** Requiring users to build JSON and then import it into SQLite was rejected because extraction already
produces the complete records needed for transactional publication. Keeping a separate database under each export
directory was rejected because it fragments cross-library matching and couples live storage to export locations.
