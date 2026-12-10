---
id: K-132
kind: decision
title: "Catalog continue-on-error keeps previous records of unreadable tracks and records them"
area: [AudioLibraryToolkit]
status: active
created: 2026-12-10
reviewed: 2026-12-10
cites:
  - path: AudioLibraryToolkit/src/catalog/CatalogDatabase.cpp
    symbol: "CatalogDatabase::ReadFailures"
  - path: AudioLibraryToolkit/src/catalog/CatalogDatabase.cpp
    symbol: recordCatalogFailures
  - path: tests/audio_library_integration.py
    symbol: ConversionTests.test_catalog_continue_on_error_keeps_previous_records_and_records_failures
---

**Fact:** The catalog stays strict by default (K-035): one unreadable accepted track publishes nothing. With the
opt-in error policy (`catalog --continue-on-error`, worker `continueOnError`), the unreadable track is removed from
the publication, its previous SQLite record and its album are not soft-removed, readable tracks are committed, and
the track is upserted into `catalog_failures` (stage, code, message, run, first/last failure, attempts) by
`recordCatalogFailures`; a later run that reads it deletes the row. The run still ends `failed` (exit 1,
`catalog-tracks-failed`), never success. `--max-errors N` pauses an active job (`error-limit`) without publishing.

**Why it matters:** On large libraries a single bad file otherwise blocks every catalog update. Treating an
unreadable track as missing would soft-remove its record and album and change duplicate results; reporting success
would hide the failure (the K-035 trap). Failures must stay visible and retryable from the database.

**Rejected:** Making continue the default (silently changes the strict K-035 guarantee); dropping unreadable tracks
like missing files (loses good previous data); keeping failures only in the job journal (lost on dismiss, invisible
to the database/Desktop review and to runs without a job); a separate per-run failure file (not queryable per collection).
