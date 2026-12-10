---
id: K-096
kind: decision
title: "FLAC output policies live in Tools.FFmpeg.Flac and per-run overrides are validated, strict and never persisted"
area: [AudioLibraryToolkit]
status: active
created: 2026-12-03
reviewed: 2026-12-10
cites:
  - path: AudioLibraryToolkit/src/app/AppSettings.cpp
    symbol: "AppSettingsJson::ApplyFlacOverrides"
  - path: AudioLibraryToolkit/src/conversion/FolderConvert.cpp
    symbol: FolderConvert.PrepareConversion
  - path: tests/audio_library_integration.py
    symbol: ConversionTests.test_flac_format_policies_apply_per_run_and_never_change_the_config
---

**Fact:** Every user-tunable FLAC output policy (sample-rate/bit-depth modes, channel downmix, frame size, existing-FLAC
handling, extra source formats, lossy-source policy, HDCD/de-emphasis/DSD handling, tag, cue and artwork rules) is a
member of `Tools.FFmpeg.Flac` (config 1.11.0). Defaults reproduce the previous 16-bit/44.1 kHz output. A single run may
override any member through CLI `--flac-set Key=Value` or worker `convert.parameters.flac`;
`AppSettingsJson::ApplyFlacOverrides` validates the object against the complete schema, rejects unknown keys and bad
values, merges it over the configured profile inside `FolderConvert::PrepareConversion`, and records it as
`flacOverrides` in `conversion-audit.json`. The configuration file is never written by an override. Seek tables and
padding are deliberately not configurable: FFmpeg's FLAC muxer always writes the MD5 and an 8 KiB padding block and no
seek table. Metadata sidecars stay a `Conversion` setting shared with MP3 (K-038).

**Why it matters:** A client (the Desktop "FLAC settings for this run" panel) must be able to change encoding for one
conversion without silently altering the stored defaults, and a typo must fail the request instead of producing a
differently encoded library. Presenting seek-table or padding switches would promise behaviour FFmpeg cannot deliver.

**Rejected:** Persisting session overrides when the user confirms (surprising and shared between runs); ignoring unknown
override keys (silent no-ops); a free-form argument string (would bypass the read-only source and install-after-verify
rules, K-084); a separate FLAC config section per policy group (the groups are presentation only and live in the
Desktop tabs).
