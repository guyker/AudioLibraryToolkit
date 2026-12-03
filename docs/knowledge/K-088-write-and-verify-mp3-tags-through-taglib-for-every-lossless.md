---
id: K-088
kind: decision
title: "Write and verify MP3 tags through TagLib for every lossless source"
area: [AudioLibraryToolkit]
status: active
supersedes: [K-067]
created: 2026-12-03
reviewed: 2026-12-03
cites:
  - test: ConversionTests.test_mp3_taglib_preserves_repeated_date_values_without_sidecar
  - test: ConversionTests.test_mp3_converts_lossless_non_flac_sources_and_skips_lossy
  - path: AudioLibraryToolkit/src/metadata/Mp3TagMetadata.cpp
    symbol: Mp3TagMetadata.WriteFromSource
  - path: AudioLibraryToolkit/src/metadata/Mp3TagMetadata.cpp
    symbol: Mp3TagMetadata.ReadSourceProperties
  - path: AudioLibraryToolkit/src/metadata/Mp3TagMetadata.cpp
    symbol: Mp3TagMetadata.Read
  - path: AudioLibraryToolkit/src/metadata/PreservationAudit.cpp
    symbol: PreservationAudit.Compare
---

**Fact:** `Mp3TagMetadata::WriteFromSource` replaces FFmpeg's MP3 text properties with ID3v2.4 properties written by
TagLib. Native FLAC sources use their native comments after tag-issue resolutions; other sources use TagLib's unified
`FileRef::properties()` (empty values skipped). `PreservationAudit::Compare` reads the output through
`Mp3TagMetadata::Read` and, for non-FLAC sources, compares against the same TagLib source properties so both sides
use one vocabulary. When TagLib cannot open a source (for example M2TS), FFmpeg's mapped tags are kept and the audit
compares FFmpeg's source dictionary, which fails closed on vocabulary differences. Repeated `DATE`/`YEAR` values are
combined; metadata not represented in ID3 still requires a verified sidecar (FLAC only).

**Why it matters:** FFmpeg's simplified dictionaries cannot establish ID3 frame multiplicity and name tags
differently per container (RIFF INFO, APE, MP4). Comparing FFmpeg source tags against TagLib output tags would fail
valid conversions or hide losses.

**Rejected:** Relying on FFmpeg dictionaries alone (repeated ID3 values unverifiable, alias frames); requiring
sidecars for every MP3 (changes the opt-in policy); comparing FFmpeg source tags with TagLib output tags (mismatched
vocabularies).
