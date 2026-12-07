---
id: K-122
kind: decision
title: "Keep native FLAC metadata archives optional"
area: [AudioLibraryToolkit]
status: active
supersedes: [K-053]
created: 2026-12-07
reviewed: 2026-12-07
cites:
  - path: AudioLibraryToolkit/src/app/AudioLibraryToolkitMain.cpp
    symbol: CatalogConfiguredLibraries
  - path: AudioLibraryToolkit/src/app/AudioLibraryToolkitMain.cpp
    symbol: ScanFolderAndCreateJSON
---

**Fact:** `CatalogConfiguredLibraries` publishes catalog records to SQLite whether or not archive output is selected.
Native FLAC metadata archives are an independent optional export, default off, with a per-run menu choice and CLI/worker
sink selection; each enabled run gets its own manifest and never copies audio frames.

**Why it matters:** Native metadata archives can be large and cover only supported native FLAC metadata. Keeping
them independent lets users catalog and match all supported tracks through SQLite without opting into archive output,
and prevents archive policy from changing catalog contents.

**Rejected:** Requiring archives on every catalog run was rejected because users may want records without a byte-exact
metadata backup. Disabling catalog publication when archives are off was rejected because archive output is not the
authoritative catalog and is not required for duplicate matching.
