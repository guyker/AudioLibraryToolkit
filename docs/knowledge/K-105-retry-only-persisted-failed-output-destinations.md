---
id: K-105
kind: trap
title: "Retry only persisted failed output destinations"
area: [AudioLibraryToolkit]
status: active
created: 2026-12-04
reviewed: 2026-12-04
cites:
  - path: AudioLibraryToolkit/src/app/ApplicationServices.cpp
    symbol: manageJobs
  - path: AudioLibraryToolkit/src/conversion/FolderConvert.cpp
    symbol: "FolderConvert::PrepareConversion"
---

**Fact:** Failed conversion records persist output-relative destination keys. Retry rejects legacy records without
those identities, selects only the recorded targets, forces existing failed destinations through replacement, and
persists that target restriction if the retry pauses or is interrupted. The original failed record is removed only
after a successful retry (`manageJobs`, `FolderConvert::PrepareConversion`).

**Why it matters:** Timestamp-based update rules can skip a failed destination that appears newer than its source.
Dropping the original job before replacement succeeds can then lose the only safe retry scope and recovery path.
