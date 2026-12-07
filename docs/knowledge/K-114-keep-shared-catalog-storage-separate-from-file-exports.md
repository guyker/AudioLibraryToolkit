---
id: K-114
kind: decision
title: "Keep shared catalog storage separate from file exports"
area: [AudioLibraryToolkit]
status: superseded
supersedes: [K-065]
superseded_by: K-120
created: 2026-12-06
reviewed: 2026-12-06
cites:
  - path: AudioLibraryToolkit/src/app/AudioLibraryToolkitMain.cpp
    symbol: sharedCatalogDatabasePath
  - path: AudioLibraryToolkit/include/common/OutputLayout.h
    symbol: "OutputLayout::Catalog"
  - path: AudioLibraryToolkit/src/app/AudioLibraryToolkitMain.cpp
    symbol: ConfigureManualMp3
---

**Fact:** `OutputLayout` keeps conversion, catalog JSON, repair, and duplicate-quarantine files in distinct
operation-specific subtrees under `OutDirectory`. Separately, `sharedCatalogDatabasePath` selects one SQLite catalog
from `Catalog.DatabasePath`, or places the default `catalog.sqlite` in the versioned per-user configuration
directory; menu duplicate matching and CLI `db import` use this shared database rather than deriving a database path
from each JSON export folder. `ConfigureManualMp3` continues to prompt for manual quality, downmix, and overwrite
choices per run without persisting them.

**Why it matters:** Operation outputs must remain distinguishable, while the catalog is the durable query store used
across configured libraries and the JSON/archive files are portable exports. Their locations and lifecycles must not
be coupled: export cleanup or a NAS-based `OutDirectory` must not relocate or make the live database unsafe, and
merging menu flows must not persist one-run conversion choices.

**Rejected:** Keeping one SQLite database under each library's export folder was rejected because it fragments
cross-library duplicate matching and lets export destinations determine the live database's storage safety.
Combining unrelated operation outputs in format-only folders was rejected because it makes cleanup and discovery
ambiguous.
