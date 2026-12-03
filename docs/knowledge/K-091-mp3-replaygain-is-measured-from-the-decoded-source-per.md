---
id: K-091
kind: decision
title: "MP3 ReplayGain is measured from the decoded source per track and source folder, replacing source gain tags"
area: [AudioLibraryToolkit]
status: active
created: 2026-12-03
reviewed: 2026-12-03
cites:
  - path: AudioLibraryToolkit/src/conversion/FolderConvert.cpp
    symbol: "FolderConvert::ExecuteConversion"
  - path: AudioLibraryToolkit/src/media/LoudnessMeter.cpp
    symbol: LoudnessMeter
  - path: AudioLibraryToolkit/src/metadata/Mp3TagMetadata.cpp
    symbol: applyReplayGain
---

**Fact:** `Conversion.ReplayGain` (CLI `--replaygain`, worker `replayGain`) is `off` by default; it applies only to MP3 output (FLAC targets force it off). With `track` or `album`, a pre-pass in `FolderConvert::ExecuteConversion` decodes each planned source and measures BS.1770 integrated loudness and sample peak (`DecodeAnalyzer::MeasureLoudness`, `LoudnessMeter`), writing ReplayGain 2.0 tags relative to -18 LUFS. Album gain covers the source folder, including up-to-date siblings that are measured but not rewritten. `Mp3TagMetadata::applyReplayGain` removes every source `*REPLAYGAIN*` and `R128_*` key before writing the measured values, and the audit records the difference as non-fatal `Normalized`. A failed measurement fails that folder's conversions (`REPLAYGAIN`). Update mode leaves up-to-date files untagged; `--overwrite` retags them.

**Why it matters:** Copied source tags may be absent, stale or computed with another reference, and a lossy encode changes the audio only marginally, so measuring the lossless source gives consistent values across a library. Mixing measured and stale source gain tags in one file would make players apply the wrong gain.

**Rejected:** Copying source tags only (inconsistent or missing values; kept as the `off` behaviour). Measuring the encoded MP3 (extra decode after encoding, values depend on encoder settings). Album gain from tags (album folders define albums elsewhere in the toolkit). Enabling by default (would change existing outputs and audits).
