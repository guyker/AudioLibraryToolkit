---
id: K-081
kind: decision
title: "Remove only proven MP3 edge junk"
area: [AudioLibraryToolkit]
status: active
created: 2026-11-29
reviewed: 2026-11-29
cites:
  - path: AudioLibraryToolkit/src/repair/RepairIntegrity.cpp
    symbol: PrepareProof
  - path: AudioLibraryToolkit/src/media/DecodeAnalyzer.cpp
    symbol: "DecodeAnalyzer::Prove"
---

**Fact:** `RepairIntegrity::PrepareProof` permits only exact `mp3.leading-data`/`mp3.trailing-data` ranges from a
complete Layer III frame walk. It installs a cut only after strict output decoding and matching source/output PCM
hashes and sample counts; when strict source decode fails, the rejected packet must intersect the removed edge bytes
and its partial PCM must match the complete output. A leading cut is refused when the first frame contains Xing/Info/VBRI.

**Why it matters:** MP3 has no independent whole-stream PCM digest, and a valid frame may contain arbitrary byte
values, including zeroes. Frame boundaries and decoded PCM—not byte-value heuristics—are needed to distinguish
unframed edge junk from audio. Removing leading bytes before a gapless carrier can also change player presentation.

**Rejected:** Do not trim by searching for nonzero bytes, delete truncated frames, rewrite MPEG frames or VBR headers,
or re-encode. These approaches either lack exact evidence or can change decoded samples, seek behavior or gapless playback.
