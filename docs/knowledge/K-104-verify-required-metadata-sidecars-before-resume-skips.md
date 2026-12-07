---
id: K-104
kind: trap
title: "Verify required metadata sidecars before resume skips installed audio"
area: [AudioLibraryToolkit]
status: active
created: 2026-12-04
reviewed: 2026-12-07
cites:
  - path: AudioLibraryToolkit/src/conversion/FolderConvert.cpp
    symbol: "FolderConvert::PrepareConversion"
---

**Fact:** A journaled conversion output is reusable only when its source identity and modification time, installed
output size and modification time, and any required metadata sidecar all still verify. If the sidecar is missing or
fails `FlacMetadata::Verify` against the source, conversion planning schedules replacement rather than treating the
audio journal entry as proof that the full output is intact (`FolderConvert::PrepareConversion`).

**Why it matters:** Audio and its metadata archive are one logical conversion result. Trusting only the audio install
record can silently preserve a corrupt or missing archive after recovery.
