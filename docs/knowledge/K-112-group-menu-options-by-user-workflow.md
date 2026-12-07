---
id: K-112
kind: decision
title: "Group menu options by user workflow"
area: [AudioLibraryToolkit]
status: active
supersedes: [K-072]
created: 2026-12-06
reviewed: 2026-12-06
cites:
  - path: AudioLibraryToolkit/src/app/AudioLibraryToolkitMain.cpp
    symbol: GetUserAction
---

**Fact:** The interactive menu groups operations by user workflow: Convert library contains the supported output
targets, Catalog library extracts and stores records, Find duplicate albums reads the shared catalog, Inspect & repair
files is independent, and More tools contains maintenance actions. This replaces the former split conversion and
catalog-import menu entries.

**Why it matters:** Keeping extraction, storage and duplicate matching together removes an unnecessary manual
dependency between separate menu choices. The menu can be organized around the current product workflows rather
than preserving numeric choices from an application that has not shipped.

**Rejected:** Retaining separate menu numbers for FLAC/MP3 conversion and JSON-to-SQLite import would preserve an
obsolete implementation split and constrain the first shipped menu without a compatibility benefit.
