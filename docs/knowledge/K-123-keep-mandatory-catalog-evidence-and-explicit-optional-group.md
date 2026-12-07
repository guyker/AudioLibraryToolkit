---
id: K-123
kind: decision
title: "Keep mandatory catalog evidence and explicit optional group coverage"
area: [AudioLibraryToolkit]
status: active
created: 2026-12-07
reviewed: 2026-12-07
cites:
  - path: AudioLibraryToolkit/include/catalog/CatalogExtractionSelection.h
    symbol: "CatalogExtractionSelection::GroupIds"
  - path: AudioLibraryToolkit/src/catalog/AlbumCollection.cpp
    symbol: "AlbumCollection::ImportMetadata"
  - path: AudioLibraryToolkit/src/catalog/MediaRecordJson.cpp
    symbol: SerializeMediaRecord
---

**Fact:** `CatalogExtractionSelection::GroupIds` always selects G1 identity, G2 technical properties, G3 normalized
tags and G5 structure. Optional G4 raw tags, G6 findings, G7 integrity and G8 signal are recorded in each media
record's `extractionGroups`; signal requires integrity. `AlbumCollection::ImportMetadata` and cache coverage checks
honor this selection, so a cached record is reusable only when it contains every group requested by the current run.

**Why it matters:** Duplicate matching depends on the mandatory evidence, while optional groups can save scan time or
storage when omitted. Explicit record coverage prevents consumers and incremental scans from treating absent optional
data as a completed extraction.

**Rejected:** Making every group optional was rejected because it could remove evidence needed for duplicate matching.
Inferring coverage from the scan tier alone was rejected because per-run overrides can produce different group sets
within the same tier.
