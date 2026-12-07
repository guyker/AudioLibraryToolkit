# F-007: Configuration loading

Status: active

## Behaviour
Version `1.13.0` groups settings under `Library`, `Scan`, `Catalog`, `Conversion`, `Repair`, `Duplicates`,
`Performance`, `Logging` and `Tools`; `Version` alone stays top-level. Leaf names below are relative to their
functional group.
Legacy flat files remain loadable; grouped values win if both layouts specify the same field. The shipped
commented template and Desktop tabs show the current layout.

Settings come from `config.json` in the versioned per-user configuration directory:
`%LOCALAPPDATA%\AudioLibraryToolkit\v1` on Windows, `$XDG_CONFIG_HOME/AudioLibraryToolkit/v1`
(or `~/.config/AudioLibraryToolkit/v1`) on Linux, and
`~/Library/Application Support/AudioLibraryToolkit/v1` on macOS, or an explicitly selected CLI `--config <file>`.
The previous unversioned prototype `config.json` is detected but never read, changed or migrated; the new version
starts with a fresh configuration.
Startup logs the absolute path and notes that it can be opened and edited. The working, executable and old shared directories
are not searched. On a first operational run with interactive stdin and stdout, setup asks for an output directory and
an existing input library, saves absolute paths, then creates the file; without an interactive terminal or when input
ends before setup is complete, it creates an empty template and exits with editing instructions. Each configured
`MediaDirectoryList` entry requires a unique `LibraryId` GUID; native setup and the Desktop Library Editor assign one
when a library is added. The created file is a
copy of the commented `config.default.json` shipped beside the executable or in `share/AudioLibraryToolkit`, with
setup answers filled in; if that template is missing or unusable, a warning is shown and built-in defaults are written
without comments. Help/version print the
path without creating a config.
Existing files are not overwritten by setup. Defaults contain neither an output path nor private libraries; the menu
requires an output root and an active library. CLI commands use their positional input and need either `OutDirectory`
or `--output-dir`, except `duplicates`, which does not need an output root.
`OutDirectory` and `--output-dir` are base roots; operations append the categories in the
[output layout](../../AudioLibraryToolkit/README.md#output-layout). No configuration keys are added for the layout.
Invalid `LogLevel` (outside 0–6), `AlbumsSplitThreshold <= 0`, or a negative/non-integer
`MetadataScanMaxThreads` fails. `MetadataScanMaxThreads` defaults to `0`, which uses hardware concurrency (fallback 4);
a positive value caps concurrent metadata workers per album. `LogLevel` sets the detailed session-file threshold for
both CLI and menu; CLI `--log-level` overrides it without changing console verbosity (F-010).
`MetadataSidecars` sets the conversion sidecar
`Format` (`binary`|`json`|`both`, default `binary`) and per-target policies `ConvertToFlac` / `ConvertToMp3`
(`disabled`|`optional`|`required`, default `disabled`); other values fail loading. The default template uses
JSON comments to explain these options. `disabled` never writes a sidecar; `optional` writes by default and can
be disabled for a run; `required` always writes and rejects disable requests. The menu and CLI apply the same
built-in defaults and validation to a found file (`AppSettingsJson::LoadWithDefaults`). In `MediaDirectoryList`,
`isActive` must be boolean and `mediaPath` a string when present, and active
entries require a non-empty `mediaPath`. Every entry also requires a unique `LibraryId` GUID; otherwise loading fails.
`Conversion.ParallelJobs` (integer 0-16, default `0` = hardware threads capped at 8) sets concurrent conversion
encodes, and `Conversion.ContinueOnError` (default `false`) records failed files and continues instead of stopping;
CLI `--jobs`, `--continue-on-error`/`--stop-on-error` and worker `jobs`/`continueOnError` override them per run (F-001).
`Conversion.Playlists` (default `false`) writes per-folder `.m3u8` playlists; `--playlists`/`--no-playlists` and
worker `playlists` override it.
`Conversion.LossySources` (`skip`|`copy`|`transcode`, default `skip`; other values fail loading) selects how MP3
conversion treats lossy sources (F-002); `--lossy-sources` and worker `lossySources` override it per run.
`TagIssueResolution` (`ask`|`auto`, default `ask`; other values fail loading) controls MP3 tag issues (F-002): `ask`
prompts in the menu and fails the CLI before writing; `auto` applies the recommended fixes.
`RepairCategories` sets Inspect & repair files defaults per member: `metadata=fix`, `integrity=off`, `container=off`,
`decode=off`. A run can override one member without replacing the others; see F-011 for valid modes and their cost.
`UseAsyncMetadataReads` controls parallel TagLib reads during scan; the previous `UseAsyncFFmpegCalls` key remains
accepted as an alias when the new key is absent. `CatalogExtensions` defaults to `.flac` and `.mp3`; additional supported TagLib formats can be
enabled explicitly. `UseFFmpegLibraryAPI` is deprecated, ignored with a warning, and omitted when configuration is
saved. `ScanFlacMetadataArchives` is `none`, `binary`, `json` or `both`, default `none`, setting the default format of
optional original FLAC metadata archives for catalog runs independently of conversion `MetadataSidecars`; menu,
Desktop and CLI choices can override it for one run. A legacy boolean still loads (`true` means `binary`).
`JsonBatchTargetBytes` is a non-negative integer, default `0` (disabled); a positive value sets a hard JSON batch
size limit. Large albums split into track fragments; a track that cannot fit fails the scan.
`Catalog.DatabasePath` defaults to empty, selecting the shared `catalog.sqlite` in the versioned per-user
configuration directory. A configured override selects the shared SQLite catalog location. `Catalog.StorageKind`
defaults to `auto`; network and unclassified storage are rejected, and explicit `network` always refuses live catalog
use.

`Tools.FFmpeg.Executable` defaults to `"bundled"`. Omitted/empty values and legacy `"ffmpeg"` / `"ffmpeg.exe"`
values select the app-relative encoder, not PATH. Absolute external paths remain supported with a warning;
other bare names, relative paths, embedded NUL and non-string values fail validation. The old
`FLACSettings.ffmpeg_exe_name` alias remains readable. Loaded aliases normalize in memory; existing
configuration files are not automatically rewritten.
The same rules apply to worker read/validate/save (F-013).

### FFmpeg tuning

The following settings live under `Tools.FFmpeg`. They tune format behavior, not raw shell commands.
Preparation captures effective profiles; later encoding and output verification use that snapshot.
Input/output paths, stream mapping, codec/container identity, tag preservation, overwrite/error handling, progress
and strict repair proof remain fixed safeguards. MP3 tags stay ID3v2.4 for TagLib writing and auditing.

| Setting | Default / allowed values | When used |
|---|---|---|
| `Flac.SampleRateHz` | 44100; 8000-655350 Hz | FLAC output rate, verified after encoding |
| `Flac.BitsPerSample` | 16; 16 or 24 | FLAC output PCM depth; 24-bit uses a 32-bit storage sample format |
| `Flac.CompressionLevel` | -1; -1 or 0-12 | -1 leaves FFmpeg's default; explicit levels tune size/encoding work |
| `Mp3.SampleRateHz` | 0; 0 or a supported MP3 rate | 0 preserves 44100/48000 source rates; otherwise uses fallback; explicit values force resampling as needed |
| `Mp3.FallbackSampleRateHz` | 48000; supported MP3 rates | Rate used by the automatic policy for other accepted source rates |
| `Mp3.VbrQuality` | 0; 0-9 | LAME VBR default; larger numbers lower quality/size; runtime quality takes precedence |
| `Mp3.MaxArtworkSize` | 0; 0 or 64-8192 | Pictures larger than this many pixels (either side) are scaled to fit; 0 keeps original bytes; `--max-artwork-size` / worker `maxArtworkSize` override per run |
| `Mp3.ArtworkJpegQuality` | 2; 1-31 | FFmpeg mjpeg `-q:v` for resized JPEG artwork (1 best); PNG artwork stays PNG |
| `Probe.SizeBytes` | 10485760; 32-2147483647 | Linked-library metadata probe byte budget |
| `Probe.AnalyzeDurationMicroseconds` | 5000000; 0-2147483647 | Metadata stream-analysis time budget; 0 lets FFmpeg choose its default |
| `Analysis.TruePeak` | true | Analysis-tier EBU R128 inter-sample peak; off retains sample-peak/integrity work |
| `Analysis.SilenceThresholdDbfs` | -60; -120 to 0 | Analysis-tier leading/trailing decoded-sample silence threshold |

Supported MP3 rates are 8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100 and 48000 Hz.
FLAC and MP3 each have their own `Resampler` object:

| Member | Default / allowed values | Meaning |
|---|---|---|
| `Engine` | `swr`; `swr` or `soxr` | FFmpeg's native resampler or SoX resampler; missing encoder support fails explicitly |
| `DitherMethod` | FLAC `triangular`, MP3 `none` | Validated FFmpeg dither method; no arbitrary filter string |
| `FilterSize` | 32; 0-1024 | swr filter length; quality/work tradeoff |
| `PhaseShift` | 10; 0-24 | swr phase-table size exponent |
| `LinearInterpolation` | true | swr interpolation between filter phases |
| `ExactRational` | true | swr uses exact rational phase count when possible |
| `Cutoff` | 0; 0-1 | Relative filter cutoff; 0 uses the engine default |
| `Precision` | 20; 15-33 | soxr precision in bits; not passed to swr |

swr-only parameters are not passed to soxr. MP3 resampling runs only when the target rate differs from the source;
it does not apply the FLAC profile or force an intermediate 16-bit quantization.
Dither methods are `none`, `rectangular`, `triangular`, `triangular_hp`, `lipshitz`, `shibata`, `low_shibata`,
`high_shibata`, `f_weighted`, `modified_e_weighted` and `improved_e_weighted`; actual availability depends on FFmpeg.

Each format's `ExtraEncoderOptions` is an integer map (booleans use 0/1), empty by default. The FLAC allowlist is
`lpc_coeff_precision` (0-15), `lpc_type` (-1-3), `lpc_passes` (1-64), `min_partition_order` /
`max_partition_order` (-1-8), `prediction_order_method` (-1-5), `ch_mode` (-1-3),
`exact_rice_parameters` / `multi_dim_quant` (0/1), and `min_prediction_order` /
`max_prediction_order` (-1-32). MP3 permits `reservoir`, `joint_stereo`, `copyright`, `original` (0/1)
and `cutoff` (0-24000 Hz). Unknown names, non-integers, out-of-range values and reversed min/max orders fail validation.
ABR is not exposed: VBR remains the rate-control mode. Arguments are passed as vector elements, never shell text.

### FLAC output settings (config 1.11.0)

`Tools.FFmpeg.Flac` also holds the policies below, in the same order as the Desktop "FLAC output" tab. Every default
preserves the pre-1.11.0 behaviour (fixed 16-bit/44.1 kHz, no downmix, re-encode every source, copy lossy audio, keep
tags and `.cue` files unchanged). Policies are applied during preparation and verified before installation.

| Setting | Default / allowed values | Effect |
|---|---|---|
| `SampleRateMode` | `fixed`; `fixed`, `keep`, `cap`, `family` | `fixed` uses `SampleRateHz`; `keep` preserves the source rate; `cap` keeps the rate up to `SampleRateHz`; `family` keeps the 44.1 or 48 kHz family and picks the highest rate in it not above `SampleRateHz` |
| `BitDepthMode` | `fixed`; `fixed`, `keep`, `cap` | `keep` preserves 16/24-bit sources (32-bit and float become 24-bit); `cap` never exceeds `BitsPerSample` |
| `Channels.Downmix` | `keep`; `keep`, `stereo` | `stereo` folds multichannel audio with `Channels.MatrixEncoding` (`none`, `dolby`, `dplii`) and the `CenterMixLevel`, `SurroundMixLevel`, `LfeMixLevel` gains (0-1) |
| `Channels.AssumeLayout` | `auto` | A named layout relabels files with a wrong or missing layout; it applies only when the channel count matches |
| `Encoder.FrameSize` | 0; 0 or 16-65535 | Samples per block; 0 keeps FFmpeg's choice |
| `ExistingFlac` | `reencode`; `reencode`, `copy-matching`, `keep-format` | `copy-matching` copies a FLAC whose rate, depth and channels already match (with no relabel, downmix, HDCD or de-emphasis, no cue segment, and `Artwork` unchanged); `keep-format` recompresses with the source rate, depth and channels |
| `Sources.ExtraFormats` | `[]` | Extra lossless extensions (`.aif .aiff .aifc .tta .shn .tak .w64 .caf .rf64 .mlp .thd .mka`) accepted as sources; every file is probed |
| `Sources.LossySources` | `copy`; `copy`, `skip` | Lossy audio other than AAC `.m4a` is never transcoded to FLAC: `copy` keeps it as a companion, `skip` leaves it out (including lossy-coded `.m4a`, which `copy` still converts as before) and lists it in the audit `skippedAudio` |
| `Sources.Hdcd`, `Sources.RemovePreEmphasis` | false | Opt-in HDCD decoding (20-bit audio written as 24-bit) and CD de-emphasis for 44.1 kHz sources |
| `Sources.DsdSampleRateHz`, `DsdGainDb`, `DsdLowPassHz` | 0, 0.0, 0 | DSD-to-PCM rate (0 follows the rate mode; otherwise 8000-705600), gain (-24 to 24 dB) and low-pass (Hz, 0 disabled) |
| `Tags.NormalizeKeys` | false | Rename alias tag keys (TRACK, DISC, ALBUM ARTIST, YEAR...) to the standard names; TagLib uppercases keys |
| `Tags.EncoderTag` | `keep`; `keep`, `remove` | `remove` drops the encoder tag; FFmpeg's vendor string (`Lavf...`) cannot be removed |
| `Tags.ReplayGain` | `keep`; `keep`, `strip`, `track`, `album` | Copy, remove or recompute ReplayGain from the converted audio |
| `Cue` | `keep`; `keep`, `embed`, `split` | `embed` also stores the cue text in the CUESHEET tag of whole-image outputs (the `.cue` is still copied); `split` cuts an image into `NN - Title.flac` tracks and does not copy the `.cue` |
| `Artwork.MaxSize`, `JpegQuality`, `FrontCoverOnly`, `EmbedFolderArt` | 0, 2, false, false | Scale larger pictures to fit (64-8192; 0 keeps bytes), resized JPEG quality (1-31), keep only the front cover (first picture when none is marked front), embed a `cover`/`folder`/`front`/`albumart` file only for tracks with no picture |

Defaults for the remaining keys are in `config.default.json`. A run may override any member of this object without
changing the file: CLI `convert --flac-set Key=Value` (repeatable, dotted names such as `Channels.Downmix=stereo`) and
worker `convert.parameters.flac` (F-012). Overrides are validated against the full `Flac` schema, unknown keys are
rejected, and the effective values are recorded as `flacOverrides` in `conversion-audit.json` (F-003). Seek tables and
padding are not configurable: FFmpeg's FLAC muxer always writes the STREAMINFO MD5 and an 8 KiB padding block and no
seek table.

The worker configuration API reads the same per-user file or explicit `configPath`. Read and validate operations
return defaults for a missing file without creating it. A save applies only supplied keys: nested objects
are merged member by member, while any other value, including `MediaDirectoryList` and
`CatalogExtensions`, replaces the existing value. It validates the merged JSONC with backend rules, and requires the
unchanged content revision returned by the last read. A conflict requires reloading rather than overwriting external
edits. Saving from a missing snapshot creates a config from built-in defaults plus the patch; there is no prior file
to back up. Replacing an existing file preserves comments and unknown keys (except inside a replaced list), creates
a `<config>.bak` recovery copy, and atomically replaces the file. Desktop code does not write backend config files
directly. `ExtraEncoderOptions` replaces as a whole, so an empty map clears prior encoder tuning.
The explicit worker `initializeDefaultConfig` operation instead creates a blank editable config from the
shipped commented template when valid, or built-in defaults otherwise; it never presets library/output paths or
overwrites an existing file.

After upgrading, run the installed `bin/migrate_config.py` to merge the shipped template into the per-user
config, or pass `--config <file>`. `--check` reports whether migration is needed and writes nothing.
Existing values, lists, comments and unknown settings survive; known legacy aliases keep their effective
value. Version `1.2.0` relocates known flat fields into the groups, migrates the encoder alias and removes the unused
quality-metrics key; `1.3.0` adds the conversion parallelism and continue-on-error keys; `1.4.0` adds `Conversion.Playlists`; `1.5.0` adds `Conversion.LossySources`; `1.6.0` adds `Tools.FFmpeg.Mp3.MaxArtworkSize` and `ArtworkJpegQuality`; `1.7.0` adds `Conversion.ReplayGain`. `1.8.0` adds the `Tools.FFmpeg.Opus`/`Aac` profiles and the `ConvertToOpus`/`ConvertToAac` sidecar policies; `1.9.0` adds `Conversion.Presets`; `1.10.0` adds `Conversion.SplitCueSheets`; `1.11.0` adds the FLAC output policies above; `1.12.0` groups the settings; `1.13.0` changes `Scan.ScanFlacMetadataArchives` from a boolean to a `none`/`binary`/`json`/`both` format and migrates a legacy boolean to `none` or `binary`. The version advances only with a successful, revision-checked replacement and backup (K-082).
An invalid or newer file is not downgraded. Normal startup does not migrate files.

## Entry points
- `app/AppSettings.cpp#AppSettingsJson::LoadForCommandLine` (CLI), `app/AppSettings.cpp#AppSettingsJson::AppSetting` (menu),
  both through `app/AppSettings.cpp#AppSettingsJson::LoadWithDefaults`
- `include/app/AppSettings.h#AppSettingsJson::GetDefaultSettings`, `app/AppSettings.cpp#AppSettingsJson::CreateInitialConfiguration`,
  `app/AppSettings.cpp#AppSettingsJson::FindDefaultConfigTemplate`, `AudioLibraryToolkit/config.default.json`,
  `include/app/AppSettings.h#MediaDirectoryElement`

## Design and knowledge
- DESIGN: `AudioLibraryToolkit/DESIGN.md` → Configuration
- K-110 versioned configuration and no prototype-config import
- K-084 configurable format profiles without configurable safety arguments

## Acceptance checks
- [x] A check leaves the config and backup untouched; applying an upgrade adds missing nested settings and
      changes `Version` together. Repeating it on a current file does not replace the backup. A stale revision,
      incompatible type, duplicate key or unsupported version leaves the original intact.
- [x] Flat configuration migration preserves values, unknown fields and JSONC header/member/footer comments,
      creates functional groups, and removes the obsolete metric.
- [x] Format/probe/analysis settings round-trip; unsafe options and invalid ranges are rejected.
- [x] Worker save of an empty encoder-option map clears earlier tuning without resetting VBR quality.
- [ ] `--config missing.json` exits non-zero with a clear message.
- [ ] First interactive setup asks for an output directory and existing input library and saves them.
- [ ] Unicode and long paths entered on Windows are saved without corruption.
- [ ] A library path entered during setup or edited in the config with a trailing separator keeps its folder name as
      the default `mediaName`.
- [ ] Unattended or interrupted first setup creates an empty editable template and exits non-zero.
- [ ] First setup copies the commented default template; interactive answers are filled in with comments preserved;
      a missing or invalid template falls back to built-in defaults with a warning.
- [ ] The menu rejects an existing config without an output root or active library without changing the file.
- [ ] A CLI command can use an explicit input and `--output-dir` with a config containing no saved libraries.
- [ ] Output-producing CLI commands without a configured or explicit output root fail clearly.
- [ ] A config in the working directory is ignored unless selected with `--config`.
- [ ] `--config` takes precedence over the per-user config; an invalid per-user config fails instead of using defaults.
- [ ] `--help` and `--version` print the configuration path without creating a file.
- [ ] `AlbumsSplitThreshold: 0` is rejected.
- [ ] Negative or non-integer `JsonBatchTargetBytes` is rejected.
- [ ] `MediaDirectoryList` must contain objects, and a closed input stream exits the configuration prompt.
- [ ] An active `MediaDirectoryList` entry with a missing, empty or non-string `mediaPath`, or a non-boolean
      `isActive`, fails loading; an inactive entry without a path is accepted.
- [ ] `MetadataScanMaxThreads: -1` is rejected; `0` selects automatic concurrency.
- [ ] `CatalogExtensions` accepts only supported extensions and matching is case-insensitive.
- [ ] `ScanFlacMetadataArchives` defaults to `none`, round-trips `none`/`binary`/`json`/`both`, loads a legacy boolean, and rejects other values.
- [ ] A legacy `UseFFmpegLibraryAPI` setting is ignored and not written back.
- [ ] `MetadataSidecars` config comments load; omitting its target policies defaults both to `disabled`.
- [ ] `MetadataSidecars.Format: "xml"` is rejected; `--no-metadata-sidecar` fails when the target policy is
      `required` and succeeds without a sidecar when it is `optional`.
- [ ] `--metadata-sidecar json` writes JSON sidecars under a `disabled` policy without changing the config file;
      `--metadata-sidecar none` fails under `required`; combining it with `--no-metadata-sidecar` is rejected.
- [ ] `mediaName` containing a path separator is rejected by scan/import.
- [x] Worker reads/validation of a missing config do not create a file; explicit save creates it from built-in defaults
      without a backup, while `initializeDefaultConfig` uses the shipped template when valid and refuses overwrite.
- [x] `initializeDefaultConfig` creates a blank config from the shipped template/defaults and refuses overwrite.
- [ ] Worker config validation rejects invalid values without changing the existing file.
- [ ] Bundled aliases normalize without changing an existing file; absolute Unicode paths round-trip, while relative
      paths, non-string values and embedded NUL fail validation.
- [ ] Config saves preserve JSON comments and unknown keys, including inside a partly patched `FLACSettings` or
      `MetadataSidecars`, create a recovery backup when replacing an existing file, and reject stale revisions.

## Known limitations
- Old database/output-name and ignored FFmpeg argument-string fields may remain on disk for compatibility;
  they are not active serialized settings or runtime overrides.
