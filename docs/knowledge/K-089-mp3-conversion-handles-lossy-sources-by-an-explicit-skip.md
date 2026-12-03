---
id: K-089
kind: decision
title: "MP3 conversion handles lossy sources by an explicit skip, copy or transcode policy"
area: [AudioLibraryToolkit]
status: active
supersedes: [K-087]
created: 2026-12-03
reviewed: 2026-12-03
cites:
  - path: AudioLibraryToolkit/src/conversion/FolderConvert.cpp
    symbol: FolderConvert.PrepareConversion
  - path: AudioLibraryToolkit/src/conversion/MediaConversionTask.cpp
    symbol: IsLosslessAudioCodec
  - path: AudioLibraryToolkit/src/conversion/MediaConversionTask.cpp
    symbol: MediaConversionTask.ConvertFile
  - path: tests/audio_library_integration.py
    symbol: ConversionTests.test_mp3_converts_lossless_non_flac_sources_and_skips_lossy
  - path: tests/audio_library_integration.py
    symbol: ConversionTests.test_mp3_lossy_source_policy_copies_or_transcodes
---

**Fact:** In MP3 mode `FolderConvert::PrepareConversion` converts `.flac` and every probed lossless source
(`IsLosslessAudioCodec`), as in K-087. Lossy or unreadable audio follows `ConversionOptions::lossySources`
(`Conversion.LossySources`, CLI `--lossy-sources`, worker `lossySources`; default `skip`): `skip` lists it in
`skippedAudio`; `copy` plans it as a byte-verified companion copy (`FolderConversionPlan::lossyCopies`, audit
`copiedLossyAudio[]`); `transcode` re-encodes non-MP3 lossy codecs through `MediaConversionTask::ConvertFile` with a
lossy warning, but sources whose codec is already MP3 are copied, never re-encoded. Unreadable files are always skipped.
A folder with lossy copies or transcodes counts as having conversions, so it is not omitted. FLAC mode is unaffected.
Folder skipping, companion and sidecar rules from K-087 otherwise still apply.

**Why it matters:** Mixed libraries (an album with a few AAC/MP3 bonus tracks) become incomplete under a skip-only
rule, but silently transcoding lossy audio compounds generation loss. The default keeps the safe behaviour; the
other modes are explicit user choices recorded in the audit.

**Rejected:** Transcode-everything as the default (silent lossy-to-lossy); re-encoding MP3 sources to MP3 under
`transcode` (pure generation loss with no format benefit); a skip-only rule (incomplete albums).
