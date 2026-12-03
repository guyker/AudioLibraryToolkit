# F-002: Convert FLAC to MP3 (and other lossy targets)

Status: active

## Behaviour
Converts `.flac` files under a source folder to LAME VBR MP3 (`-q:a 0`–`9`, configured default 0) in
`<root>/converted-mp3/<source folder name>/`, preserving mapped tags in ID3v2.4 (no ID3v1), cover art and chapters.
TagLib replaces the encoded MP3's text properties from the FLAC comments, preventing FFmpeg-generated alias frames
from duplicating tag values, and reads the saved ID3 properties for preservation verification. 44.1/48 kHz
sources keep their rate by default; others are resampled to 48 kHz. `Tools.FFmpeg.Mp3` can select an explicit supported
rate, fallback, VBR quality, typed resampler and allowlisted encoder options. CLI/worker/per-run Desktop quality
overrides the configured default. MP3 does not first apply the FLAC profile or reduce intermediate depth; tags remain
ID3v2.4 because TagLib rewrites and verifies them. Multichannel sources are rejected unless downmix is enabled.
A `.flac-metadata` sidecar beside each MP3 preserves the original FLAC metadata byte-for-byte when enabled;
`MetadataSidecars` can select a readable `.flac-metadata.json` form or make it optional/disabled (disabled by
default; F-007). Sidecars remain necessary for FLAC metadata that ID3 cannot represent; without a verified sidecar,
loss of such metadata still fails the conversion.
Lossless non-FLAC audio (WAV/AIFF PCM, ALAC, APE, WavPack, TTA, DSD; detected by probing the codec) is converted too:
its tags are read through TagLib and verified against the same view, and no sidecar is written. Lossy audio (for
example AAC, MP3, Ogg Vorbis, Opus) follows `LossySources`/`--lossy-sources`/worker `lossySources`: `skip`
(default) reports it in `skippedAudio`; `copy` copies it unchanged and lists it in `copiedLossyAudio`; `transcode`
re-encodes it to MP3 with a lossy-quality warning, but copies MP3 sources unchanged. Copied lossy tracks appear in
folder playlists. Embedded artwork is copied byte-identical unless `Tools.FFmpeg.Mp3.MaxArtworkSize` /
`--max-artwork-size` / worker `maxArtworkSize` is above 0, which scales only larger pictures to fit (K-090).
`ReplayGain`/`--replaygain`/worker `replayGain` `track` or `album` measures the source audio (ReplayGain 2.0,
-18 LUFS) and writes track, and per source folder album, gain/peak tags replacing source gain tags (K-091).
`SplitCueSheets`/`--split-cue`/worker `splitCueSheets` cuts a single-file album with a matching `.cue` sheet into
`NN - Title` tracks tagged from the sheet, keeping artwork; the `.cue` is not copied. Unreadable or unmatched sheets
are logged and the image converts whole. Track ReplayGain uses the image's measurement for that span.
Companions are copied, except that the topmost folders containing audio but no conversion or lossy
copy (for example MP3-only albums under `skip`) are omitted with all their files and listed in
`conversion-audit.json` (`skippedUnchangedDirectories`), as in F-001. Preparation reports the same discovery and planning
progress as FLAC conversion (F-001). Execution also shares F-001's overall installed-file and current-track progress:
one updating line across libraries, with the track's encoding percentage and verification/install stages.
Real encoding measurements trigger immediate interactive redraws. Startup shows `Starting encoder` until the
first measurement; very short encodes may finish without an intermediate percentage.
Audio-specific encoder timestamps keep the percentage moving even when FFmpeg 7.1 reports no mux-wide time for
files with cover art; these are real measurements, not estimated animation.
Unchanged tag-key aliases (for example `COMMENT`/`DESCRIPTION`, `DATE`/`YEAR`) are not console warnings;
they remain in the session log at warning level and in the preservation audit.
Menu and CLI destination conflicts use the same concise summaries and file-only path details as FLAC conversion
(F-001, F-010); enabling overwrite never bypasses duplicate output-path conflicts.

**Opus and AAC targets.** `--to opus` (Ogg Opus via libopus, always 48 kHz, `converted-opus`) and `--to aac`
(AAC-LC `.m4a` via FFmpeg's native encoder, `converted-aac`) share this pipeline: the same accepted inputs, lossy-source
policy, ReplayGain, tag-issue handling, preservation audit and install-after-verification. Bitrate comes from the
target profile (`Tools.FFmpeg.Opus`/`Aac.BitrateKbps`) or `--bitrate`/worker `bitrate`; multichannel is kept (up to 8
channels) unless downmixed. Tags and pictures are written by TagLib; Opus pictures never pass through FFmpeg because
the Ogg muxer rejects picture streams. Opus gain uses R128 tags (K-092). Artwork resizing remains MP3-only.

**Conversion presets.** `Conversion.Presets` names reusable bundles of a target and its options. `--preset` or worker
`preset` fills only the run options left unset, so explicit options win; a conflicting explicit target or an unknown
name is rejected before any work. The Desktop Convert page pre-fills its form from a chosen preset and sends the
resulting explicit options.

**Tag issues.** Preparation detects tag issues that MP3 cannot carry unchanged: empty values, numeric (ID3v1) genres,
values containing NUL, FLAC-only blocks (application, cuesheet, seektable, reserved) and ReplayGain tags. Empty
values and FLAC-only blocks are not reported when a verified sidecar is enabled. Each issue type offers choices with
the app's recommendation first (for example drop empty values, map genre numbers to names, split NUL values,
discard FLAC-only blocks, keep ReplayGain); every type can also skip the affected files or stop.
- Menu: after the preview, one prompt per issue type; Enter takes the recommendation. The choice applies to every
  affected file; the file list goes to the session log. Skipped files are omitted, and a folder left without audio
  is omitted with its companions.
- CLI and `TagIssueResolution: "ask"` (default): the run fails before writing anything, with a per-type summary and a
  hint. `"auto"` applies the recommendations in both menu and CLI.
- Applied resolutions are audited as `Normalized` (or `SourceOnly` for discarded blocks) instead of failing, and are
  listed in `conversion-audit.json` (`tagIssueResolutions`, `skippedByTagIssue`). Without a resolution, the audit
  remains fail-closed.

## Entry points
- `AudioLibraryToolkit convert <input> --to mp3 [--mp3-quality N] [--downmix-to-stereo] [--overwrite|--update] [--jobs N] [--continue-on-error]` →
  `app/AudioLibraryToolkitMain.cpp#RunWithArguments`
- Menu option 6 → `app/AudioLibraryToolkitMain.cpp#ConvertFLACToMP3` (prompts in `app/AudioLibraryToolkitMain.cpp#ConfigureManualMp3`)
- `AudioLibraryToolkit convert <input> --to opus|aac [--bitrate N]` (same remaining options).
- `AudioLibraryToolkit convert <input> --preset <name>` (`Conversion.Presets`; explicit options win).
- Worker `convert` with `target: "mp3"`, `"opus"` or `"aac"` → `app/WorkerProtocol.cpp#makeOptions` → `app/ApplicationServices.cpp#ApplicationServices::Run` (F-012).
- `include/conversion/ConversionOptions.h#ConversionOptions`, `conversion/MediaConversionTask.cpp#conversionArguments`,
  `metadata/FlacMetadata.cpp#FlacMetadata::Save`, `metadata/Mp3TagMetadata.cpp#Mp3TagMetadata::WriteFromSource`,
  `metadata/Mp3TagMetadata.cpp#Mp3TagMetadata::Read`, `metadata/Mp3TagIssues.cpp#Mp3TagIssues::Detect`,
  `metadata/Mp3TagIssues.cpp#Mp3TagIssues::Resolve`, `conversion/FolderConvert.cpp#ApplyTagIssueResolutions`,
  `app/AudioLibraryToolkitMain.cpp#ResolveMenuTagIssues`

## Design and knowledge
- DESIGN: `AudioLibraryToolkit/DESIGN.md` → Conversion; Files and schemas (sidecar)
- K-038 metadata sidecar policy, K-065 output layout and retained menu defaults,
  K-029 preservation audit, K-089 lossless MP3 sources and skipped folders, K-088 TagLib MP3 tag writing and verification,
  K-084 independent configurable format profiles, K-092 Opus/AAC tag and gain handling

## Acceptance checks
- [ ] `ctest --preset windows-debug -R mp3-conversion-integration` (or the matching Linux preset) passes.
- [ ] Menu and CLI use `converted-mp3/<library-name>`; previous `MP3` output remains untouched.
- [ ] Overall progress spans all selected libraries and counts only installed files; per-track encoding progress
      does not bypass verification, and failure finishes with `[stopped]`.
- [ ] Intermediate track measurements redraw before the one-second timer; encoder startup does not claim 0%.
- [ ] Benign tag-key aliases and selected tag fixes stay out of the console, including with file logging disabled;
      aliases remain in the session log at `info` and in `conversion-audit.json`.
- [ ] Default output probes as `mp3`, rate 44100/48000, channels = min(source, 2) only when downmix is set.
- [x] A configured 32 kHz profile and encoder tuning produce the requested rate; an explicit runtime quality
      overrides the configured VBR quality.
- [ ] Sidecar passes `FlacMetadata::Verify` against the source.
- [ ] With `MetadataSidecars.Format: "json"` the `.mp3.flac-metadata.json` archive decodes to the original bytes.
- [ ] With sidecars disabled, a FLAC with application blocks stops for a tag-issue choice (CLI `ask` fails) instead of
      silently losing them; `TagIssueResolution: "auto"` discards them with an audited `SourceOnly` entry.
- [ ] CLI `ask` with an empty value or numeric genre writes nothing and names `TagIssueResolution`; `auto` drops the empty
      value, writes `GENRE=17` as `Rock`, splits NUL values and keeps ReplayGain.
- [ ] Menu tag-issue Skip omits the affected files and their folder; Stop starts no action.
- [ ] With sidecars disabled, repeated `DATE`/`YEAR` comments are written to ID3v2.4 and verified directly through TagLib.
- [ ] `COMMENT`/`DESCRIPTION`, `ENCODEDBY` and `LABEL` values, including repeated identical values, pass verification
      without sidecars or extra FFmpeg alias occurrences; artwork and chapters remain intact.
- [ ] An MP3-only album folder is absent from the output and listed in `skippedUnchangedDirectories`.
- [x] WAV, WavPack and ALAC sources convert to tagged MP3s that pass the audit; an AAC `.m4a` is listed in
      `skippedAudio` and produces no output (`test_mp3_converts_lossless_non_flac_sources_and_skips_lossy`).
- [x] `--lossy-sources copy` copies AAC, MP3 and Opus sources unchanged and lists them in the playlist; `transcode`
      re-encodes AAC/Opus to MP3 and copies the MP3 source (`test_mp3_lossy_source_policy_copies_or_transcodes`).
- [x] `--max-artwork-size 500` scales a 1600x1200 cover to 500x375, keeps a small cover byte-identical and audits the
      resize as non-fatal `Normalized`; without it the original bytes remain
      (`test_mp3_max_artwork_size_resizes_only_oversized_pictures`).
- [x] `--split-cue` cuts a FLAC image with a 3-track cue sheet into `01 - Intro.mp3`... with cue titles, artists,
  `n/3` track numbers and durations within 0.1 s for MP3, Opus and AAC; `--update` keeps them; without it the
  image converts whole and the `.cue` is copied; sources are unchanged.
- [x] `--replaygain album` writes track and album gain/peak matching FFmpeg `ebur128` within 0.1 dB and replaces a
      stale source tag (`test_mp3_replaygain_album_tags_match_ebur128`).
- [x] `--preset` fills only unset options, an explicit option wins and a conflicting `--to` or unknown preset is
  rejected (`test_conversion_presets_fill_unset_options_and_reject_conflicts`).
- [ ] 5.1 source without downmix fails; with downmix produces stereo.
- [ ] `--mp3-quality 10` is rejected by the CLI (`app/CommandLine.cpp#ParseCommandLine`).

## Known limitations
- The bundled encoder supplies `libmp3lame`; absolute external overrides must pass capability preflight (F-013).
- Lossy-to-MP3 transcoding is not offered. Sources TagLib cannot open (for example M2TS) keep FFmpeg-mapped tags and
  may fail the audit closed when tag vocabularies differ.
