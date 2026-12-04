---
id: K-098
kind: defect
title: "Resume can accept a corrupt required metadata sidecar"
area: [AudioLibraryToolkit]
status: fixed
fixed_by: K-104
created: 2026-12-04
reviewed: 2026-12-04
cites:
  - path: AudioLibraryToolkit/src/conversion/FolderConvert.cpp
    symbol: "FolderConvert::PrepareConversion"
---

**Fact:** `FolderConvert::PrepareConversion` accepts a journaled audio destination on resume when its required
metadata sidecar merely exists. The resumed audio is excluded from execution and final sidecar verification.
A generated-fixture reproduction paused MP3 conversion after one install, replaced that output's binary metadata
sidecar with invalid bytes, and resumed successfully while retaining the corrupt archive.

**Why it matters:** Successful resume can falsely claim that original native FLAC metadata remains preserved.
Resume must verify required sidecars before keeping the associated audio, or redo the audio/sidecar item through
the normal verified installation path. This is a defect, not an exception to K-097 or the preservation contract.
