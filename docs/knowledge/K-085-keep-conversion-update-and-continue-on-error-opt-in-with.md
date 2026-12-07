---
id: K-085
kind: decision
title: "Keep conversion update and continue-on-error opt-in with mtime staleness"
area: [AudioLibraryToolkit]
status: superseded
superseded_by: K-117
created: 2026-12-03
reviewed: 2026-12-03
cites:
  - path: AudioLibraryToolkit/src/conversion/FolderConvert.cpp
    symbol: "FolderConvert::ExecuteConversion"
---

**Fact:** Conversion stops at the first failed file and rejects existing destinations by default. Update mode (`--update`, worker `update`, menu `UPDATE`) keeps a destination whose modification time is not older than its source (companions must also match in size) and replaces older ones through verify-then-install; it never deletes outputs whose source disappeared and is exclusive with overwrite. Continue mode (`ContinueOnError`, `--continue-on-error`, worker `continueOnError`) records failed audio/companion files, finishes the rest and ends `completed-with-errors` with exit code 1, no failure rename and no marker; structural, I/O and unexpected errors still abort.

**Why it matters:** Users rely on the safe default that nothing existing is replaced and a failure is visible immediately. Update mode does not detect profile or settings changes, so re-encoding with new FFmpeg tuning requires `--overwrite`. Clients must treat exit 1 as possibly having installed verified outputs.

**Rejected:** Content hashing or stored profile fingerprints for staleness (costly reads of every destination, new state files); deleting orphan outputs (turns conversion into a destructive mirror); making continue mode the default (hides failures and changes K-024 semantics); a separate worker status for partial success (protocol change for older clients).
