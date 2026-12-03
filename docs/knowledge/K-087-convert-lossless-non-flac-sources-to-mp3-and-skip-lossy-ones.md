---
id: K-087
kind: decision
title: "Convert lossless non-FLAC sources to MP3 and skip lossy ones"
area: [AudioLibraryToolkit]
status: superseded
supersedes: [K-066]
superseded_by: K-089
created: 2026-12-03
reviewed: 2026-12-03
cites:
  - path: AudioLibraryToolkit/src/conversion/FolderConvert.cpp
    symbol: FolderConvert.PrepareConversion
  - path: AudioLibraryToolkit/src/conversion/MediaConversionTask.cpp
    symbol: IsLosslessAudioCodec
  - path: AudioLibraryToolkit/src/conversion/FolderConvert.cpp
    symbol: writeAudit
  - path: tests/audio_library_integration.py
    symbol: ConversionTests.test_mp3_converts_lossless_non_flac_sources_and_skips_lossy
  - path: tests/audio_library_integration.py
    symbol: ConversionTests.test_flac_skips_unchanged_audio_folders_and_keeps_written_folders_complete
  - path: tests/audio_library_integration.py
    symbol: ConversionTests.test_mp3_omits_folders_with_audio_but_no_flac
---

**Fact:** In MP3 mode `FolderConvert::PrepareConversion` plans every `.flac` file and every other convertible file
whose probed first audio codec is lossless (`IsLosslessAudioCodec`: FLAC, ALAC, APE, WavPack, TTA, MLP/TrueHD, PCM
and DSD families). Lossy or unreadable convertible files (for example AAC in `.m4a`) are listed in `skippedAudio`
and never transcoded or copied; `MediaConversionTask::ConvertFile` enforces the same rule. Folder skipping is
unchanged otherwise: for both targets the topmost subtrees that contain audio but no planned conversion are omitted
with all their files and recorded in `skippedUnchangedDirectories`. FLAC without any conversion writes only its
report (`"."`); MP3 without any conversion writes nothing. In FLAC every other folder is written complete. In MP3
non-audio companions outside skipped subtrees are copied and unconverted audio is never copied. Folder names are
never changed. FLAC-metadata sidecars apply only to `.flac` sources.

**Why it matters:** Lossless libraries rarely contain only FLAC; ripped WAV/ALAC/APE/WavPack/DSD albums should
reach portable MP3 output without a separate FLAC pass. Transcoding lossy sources to MP3 compounds generation loss
and is a separate, explicit policy decision. The user does not want output album folders without converted audio.

**Rejected:** FLAC-only MP3 input (forces a two-step workflow); transcoding every convertible file including AAC
(silent lossy-to-lossy); `COPIED_UNCHANGED.txt` markers, separate unchanged trees, renamed folders, skipping
audio-free subfolders of converted albums, or copying companions of folders without converted audio (see K-066).
