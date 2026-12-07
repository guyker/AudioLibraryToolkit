---
id: K-090
kind: decision
title: "MP3 artwork resizing is opt-in and audited as a normalized picture"
area: [AudioLibraryToolkit]
status: superseded
superseded_by: K-125
created: 2026-12-03
reviewed: 2026-12-03
cites:
  - path: AudioLibraryToolkit/src/conversion/MediaConversionTask.cpp
    symbol: conversionArguments
  - path: AudioLibraryToolkit/src/metadata/PreservationAudit.cpp
    symbol: comparePictures
---

**Fact:** Embedded pictures are copied byte-identical by default (K-029). Only for MP3 output and only when
`Tools.FFmpeg.Mp3.MaxArtworkSize` (or CLI `--max-artwork-size` / worker `maxArtworkSize`) is above 0,
`conversionArguments` re-encodes each attached picture whose probed width or height exceeds the limit
(per-stream `-c:v:N`, Lanczos scale preserving aspect ratio; PNG stays PNG, others become JPEG at
`ArtworkJpegQuality`); smaller pictures keep `-c:v:N copy`. `PreservationAudit::Compare` receives the limit and,
when a supported source picture has no payload match, accepts an unused output picture that fits the limit (with the
same type/description where descriptors are verifiable), recording a non-fatal `Normalized` `picture-payload`
entry. The FLAC metadata sidecar still archives the original picture bytes when written.

**Why it matters:** Large covers (several MB) inflate every MP3 track and some players/car units reject them,
but silently altering artwork would break the preservation guarantee. Keeping resize opt-in, limited to oversized
pictures and explicitly audited keeps the default lossless-artwork contract intact.

**Rejected:** Resizing by default (changes existing output and audits). Re-encoding every picture once enabled
(needlessly degrades small covers). Treating a resized picture as payload loss (makes the option unusable).
Accepting any output picture without a size check (would hide real artwork loss). Resizing FLAC output (FLAC is
the archival target).
