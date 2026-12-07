---
id: K-125
kind: decision
title: "Verify resized artwork against an independent source encode"
area: [AudioLibraryToolkit]
status: active
supersedes: [K-090]
created: 2026-12-07
reviewed: 2026-12-07
cites:
  - path: AudioLibraryToolkit/src/conversion/MediaConversionTask.cpp
    symbol: conversionArguments
  - path: AudioLibraryToolkit/src/metadata/PreservationAudit.cpp
    symbol: comparePictures
---

**Fact:** Embedded artwork resizing is opt-in for MP3 and FLAC, and smaller images keep their original bytes.
`conversionArguments` encodes each selected resize from its source stream into both the audio container and a
separate FFmpeg checksum output. `comparePictures` checks the embedded bytes against that source-derived
checksum before reporting `Normalized`; the original bytes remain in any verified metadata archive.

**Why it matters:** Descriptor and size checks can mistake a different cover for the intended one. Reading
back the destination also catches artwork lost or replaced during muxing or later tag writes.

**Rejected:** Checking the output against a checksum of itself only verifies readback, not derivation from
the source. Comparing decoded pixels exactly would reject valid lossy JPEG resizing.
