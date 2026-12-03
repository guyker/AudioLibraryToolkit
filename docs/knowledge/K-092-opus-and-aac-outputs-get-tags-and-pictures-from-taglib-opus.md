---
id: K-092
kind: decision
title: "Opus and AAC outputs get tags and pictures from TagLib; Opus gain uses Q7.8 R128 tags"
area: [AudioLibraryToolkit]
status: active
created: 2026-12-03
reviewed: 2026-12-03
cites:
  - path: AudioLibraryToolkit/src/conversion/MediaConversionTask.cpp
    symbol: conversionArguments
  - path: AudioLibraryToolkit/src/media/LoudnessMeter.cpp
    symbol: ReplayGain::FormatR128Gain
---

**Fact:** With the bundled FFmpeg (N-128227), the Ogg muxer fails when an attached-picture (mjpeg/png) stream is mapped, so `--to opus` maps audio only and TagLib writes Vorbis comments plus `METADATA_BLOCK_PICTURE` afterwards. M4A accepts `-c:v copy` pictures (written as `covr`), but any picture stream without an explicit per-stream codec defaults to h264 and fails with EINVAL, so each picture gets its own `-c:v:N` index (counted per picture, not per argument string). Opus ReplayGain is written as `R128_TRACK_GAIN`/`R128_ALBUM_GAIN` in Q7.8 dB relative to -23 LUFS (`round((-23 - LUFS) * 256)`), as RFC 7845 players expect, while AAC uses `REPLAYGAIN_*` tags at -18 LUFS. AAC uses FFmpeg's native `aac` encoder; both targets keep up to 8 channels unless downmixed.

**Why it matters:** Mapping pictures into Ogg, or leaving an M4A picture codec implicit, makes every file with artwork fail conversion. Writing REPLAYGAIN_* tags to Opus (or applying the -18 LUFS reference) produces gains Opus players ignore or apply 5 dB wrong. MP4 stores track numbers as integer pairs, so audits must compare numbering numerically (`01` reads back as `1`).

**Rejected:** Embedding Opus pictures through FFmpeg (fails in the Ogg muxer); libfdk_aac (not in the redistributable bundle for licensing reasons); REPLAYGAIN_* tags for Opus (non-standard for Opus; R128 is the spec); forcing stereo for Opus/AAC (both formats handle multichannel natively, unlike the MP3 path).
