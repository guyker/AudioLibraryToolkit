---
id: K-094
kind: decision
title: "Cue-sheet splitting is lossy-only, cuts with atrim and verifies cue tags instead of source preservation"
area: [AudioLibraryToolkit]
status: active
created: 2026-12-03
reviewed: 2026-12-03
cites:
  - path: AudioLibraryToolkit/src/conversion/MediaConversionTask.cpp
    symbol: ConvertFile
---

**Fact:** With `SplitCueSheets`, only MP3/Opus/AAC targets split a single-file album; FLAC output keeps the image and
copies its `.cue`. `FolderConvert` plans one output per cue track (`CueSegment`); `MediaConversionTask` cuts it with an
`atrim` filter and `-map_chapters -1`, writes no metadata sidecar, replaces tags from the cue
(`Mp3TagMetadata::ApplyOverrides`) and verifies TITLE/TRACKNUMBER by readback, recording a `Normalized` `cue-split`
audit entry instead of the whole-image preservation comparison. Track ReplayGain slices the image measurement; the
peak is the image peak. Unparsable, unmatched or shared-image sheets fall back to whole-image conversion.

**Why it matters:** A track is intentionally not a lossless copy of the source file, so applying the normal
preservation comparison or per-file sidecar to segments reports false failures (observed as PRESERVATION errors).
Splitting FLAC would replace an archival image with derived files.

**Rejected:** Output-side `-ss`/`-t` trimming drops the attached cover picture. Splitting FLAC targets was rejected to
keep the lossless archive faithful to the source layout. Per-track sidecars were rejected because the source file
metadata describes the whole image, not the track.
