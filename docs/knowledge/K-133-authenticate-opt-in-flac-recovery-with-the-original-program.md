---
id: K-133
kind: decision
title: "Authenticate opt-in FLAC recovery with the original program witnesses"
area: [AudioLibraryToolkit]
status: active
supersedes: [K-080]
created: 2026-12-10
reviewed: 2026-12-10
cites:
  - path: AudioLibraryToolkit/src/repair/RepairIntegrity.cpp
    symbol: PrepareProof
  - path: AudioLibraryToolkit/src/repair/RepairIntegrity.cpp
    symbol: VerifyProof
---

**Fact:** Metadata-only inspection does not verify frames. Ordinary FLAC edits still require source/output PCM
equality, except for an independently bounded post-frame suffix authenticated by the original nonzero PCM MD5 and
declared sample count. Explicit recovery also allows those original witnesses to authenticate a bounded header or
envelope correction, but only when the full CRC-checked frame program remains byte-identical and the staged file
decodes strictly to the witnessed PCM.

**Why it matters:** A bad declaration can stop the decoder even though all samples remain present. A newly
computed digest only describes what the decoder got; it cannot tell whether damaged input lost whole frames.

**Rejected:** Enabling recovery by default, using decoder success alone, and guessing missing metadata or audio
samples would blur the distinction between verified repair and salvage.
