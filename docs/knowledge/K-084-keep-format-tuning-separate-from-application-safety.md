---
id: K-084
kind: decision
title: "Keep format tuning separate from application safety arguments"
area: [AudioLibraryToolkit]
status: active
supersedes: [K-016, K-017]
created: 2026-12-02
reviewed: 2026-12-02
cites:
  - path: AudioLibraryToolkit/src/conversion/MediaConversionTask.cpp
    symbol: conversionArguments
  - path: AudioLibraryToolkit/src/app/AppSettings.cpp
    symbol: "AppSettingsJson::loadFromJsonText"
---

**Fact:** `conversionArguments` uses independent configurable FLAC and MP3 profiles, validated by
`AppSettingsJson::loadFromJsonText`. Users may tune rate, FLAC depth/compression, MP3 VBR quality and typed
resampling/allowlisted encoder options. The default CD FLAC profile is no longer mandatory. MP3 never first applies
the FLAC depth/rate profile, and multichannel downmix remains an explicit per-run choice. Paths, mapping,
codec/container identity, tag preservation, progress, overwrite/error handling and strict repair proof stay
application-owned.

**Why it matters:** Users need to fine-tune encoding and preserve high-resolution FLAC without editing source code.
Restricting tuning to format parameters keeps that flexibility from bypassing read-only libraries and verified
output installation, or degrading MP3 through an unrelated FLAC quantization step.

**Rejected:** Mandatory CD-only FLAC output prevents the requested high-resolution profiles. Arbitrary argument
strings could override protected inputs/outputs or add unsafe operations. A shared FLAC/MP3 profile and automatic
downmix would introduce unrequested signal changes; MP3 tag-version tuning would conflict with TagLib's ID3v2.4
preservation contract.
