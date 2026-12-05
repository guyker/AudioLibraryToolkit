# AudioLibraryToolkit

AudioLibraryToolkit is a C++ command-line music library manager for Windows and Linux. Find duplicate albums, inspect
audio integrity, repair FLAC and MP3 metadata, convert audio, and export a searchable SQLite catalog.

**[Build and install](#build)** | **[Quick start](#quick-start)** |
**[Headless interface](#headless-interface)** |
**[Find duplicate albums](../docs/guides/find-duplicate-albums.md)** |
**[Repair FLAC and MP3 metadata](../docs/guides/repair-flac-mp3-metadata.md)** |
**[Contribute](../CONTRIBUTING.md)**

## What can it do?

- **Find duplicate music albums:** compare scanned albums using names, MusicBrainz IDs, FLAC MD5s and track details.
- **Scan and catalog a music library:** collect tags and audio properties in JSON, optionally check audio integrity,
  and import the results into SQLite.
- **Repair FLAC and MP3 metadata:** preview recognized problems and write repaired copies without re-encoding audio.
- **Convert audio:** create configurable FLAC files (default 16-bit / 44.1 kHz; sample rate, bit depth, channels, tags, cue sheets and artwork are all tunable) or convert lossless audio to MP3, Opus or AAC using FFmpeg.

Scanning and duplicate checking are read-only with respect to the music library. Conversion and repair write to a
separate output tree. Source libraries are strictly read-only in every option: no file or folder in a source is ever
created, modified, renamed or deleted. The interactive duplicate-review menu can optionally copy an album to
quarantine after explicit confirmation; you delete originals yourself. The only exception is a worker client
(the Desktop app) moving duplicate albums the user explicitly selected to `removed-duplicates` after a verified copy,
always keeping at least one album per group. Review matches yourself: the tool does not automatically choose which copy to keep.

## Quick start

[Build and install](#build) the application first and add its executable directory to `PATH`, then run
`AudioLibraryToolkit --help`. On the first operational run in an interactive terminal, setup asks for an output
directory and an existing music library. See
[configuration and first run](#configuration-and-first-run) for noninteractive setup and config locations.

These Windows examples use an existing `D:\Music` library and output locations outside it; replace the paths for your
own system. On Linux, use Linux paths instead.

```text
AudioLibraryToolkit scan "D:\Music" --output-dir "E:\AudioOutput"
AudioLibraryToolkit duplicates "E:\AudioOutput\catalog-json\Music"
AudioLibraryToolkit repair "D:\Music" --output-dir "E:\AudioOutput" --dry-run
AudioLibraryToolkit convert "D:\Music" --to mp3 --output-dir "E:\AudioOutput"
```

By default, scanning catalogs FLAC and MP3 without decoding audio; use `scan --tier integrity` for full-decode checks.
Run `AudioLibraryToolkit` without arguments for the interactive menu. The conversion command requires an FFmpeg
executable; lossy targets also require its `libmp3lame` (MP3) or `libopus` (Opus) encoder; AAC uses FFmpeg's native
`aac` encoder.

For example, comparing two generated copies of a FLAC track produces output like this (excerpt):

```text
Found 1 duplicate album pair(s) in 1 group(s) (exact 1, strong 0, probable 0, partial 0).

  ## CONFIDENCE: EXACT   scale: [EXACT] > strong > probable; partial (coverage-only)
    Coverage: 1/1 scanned tracks in [1], 1/1 in [2]; currently readable pairs 1/1.
    Match methods: flac-md5=1
    Exact means all paired stored FLAC MD5s matched, NOT byte-identical files or a fresh audio verification.
```

## Output layout

`OutDirectory` and CLI `--output-dir` are base roots. Menu and CLI operations use the same operation folders:

| Operation | Output below the base root |
|---|---|
| 1 / `convert --to flac` | `normalized-flac\<library-name>` |
| 2 / `scan` | `catalog-json\<library-name>` |
| 3 / confirmed duplicate quarantine copy | `quarantine\<unique-move-folder>\<album-folder>` |
| Worker duplicate move (Desktop) | `removed-duplicates\<unique-move-folder>\<album-folder>` |
| 4 / `db import` | `catalog-sqlite\<library-name>\catalog-v2.sqlite` |
| 6 / `convert --to mp3` | `converted-mp3\<library-name>` |
| `convert --to opus` / `--to aac` | `converted-opus\<library-name>` / `converted-aac\<library-name>` |
| 7 / `repair` | `repaired-metadata\<library-name>` |

Relative source paths are retained within conversion and repair output. Audits, reports and sidecars stay alongside
the output they describe. CLI commands use the input folder name; menu operations use configured `mediaName` when set.
Conversion preparation rejects internal `.afc-convert-...` temporary files in the source with recovery guidance;
review them before moving them outside the source tree. No artifacts are automatically deleted or ignored.

Menu options 3 and 4 automatically read option 2's `catalog-json` output. If that library's new catalog folder is
absent, they can read the previous `<base-root>\<library-name>` scan folder with a warning. Old and new batches are
never merged, and an empty or corrupt new catalog does not fall back to older data. Explicit CLI catalog inputs can
still point to previous scan locations.

Previous `FLAC`, `MP3`, `FIXED`, `deleted` and catalog folders are not renamed, moved or deleted. Existing databases at
previous locations are not migrated; importing into a new database location creates a new catalog there.

## Detailed overview

<h3>Configuration Management:</h3>
1. It reads application settings (output directories, logging levels, scan formats/tiers, conversion sidecar policy, and media library paths) from the per-user config.json.
2. First-time setup creates an editable per-user configuration and requires an output directory and input library.

<h3>Audio File Discovery and Metadata Collection:</h3>
1. It scans specified directories (recursively) to find audio files (FLAC, MP3, etc.).

<h3>For each accepted audio file, the scan uses TagLib to extract catalog metadata, including:</h3>
1. Normalized multi-value tags and source-scoped raw tag entries (including ID3 frame identity where available).
2. Technical format properties, filesystem size/time, and embedded picture descriptors.
3. Explicit reader support and analysis status; the default `catalog` tier does not decode audio, while the
   `integrity` and `analysis` tiers perform decode-based checks and signal measurements.
Generated scan batches use schema v2, documented in `docs/schemas/media-catalog-v2.schema.json`.
FFmpeg container and stream tags are retained separately in the raw inventory when probing succeeds.
`CatalogExtensions` defaults to `.flac` and `.mp3`; M4A/MP4, Ogg/Opus, WavPack/APE, WAV and AIFF can be enabled
explicitly. Native metadata inventory is partial for FLAC/MP3 and unsupported for those additional formats.

<h3>Album Organization and Persistence:</h3>
1. It organizes the discovered audio files into "albums" based on their folder structure.
2. It can save this collected album and track metadata into JSON files, potentially splitting large collections into multiple JSON files for easier management.
3. It can also load album and track metadata from these previously saved JSON files.
4. It can export the collected metadata into a SQLite database for structured storage and querying.

<h3>Audio File Conversion/Processing (Limited Scope):</h3>
1. The `convert` command uses FFmpeg to write FLAC or convert FLAC to MP3 into a separate output tree and leaves source files unchanged. The legacy menu remains available without arguments during the CLI transition.

<h3>Duplicate Album Detection and Comparison:</h3>
1. A key feature is finding "duplicate" albums within the scanned collection (`DuplicateMatcher`). Candidates share a
   normalized album name (case, accents and punctuation ignored), a MusicBrainz release ID, or a stored FLAC MD5.
   Track pairing maximizes matched tracks; its deterministic search order prefers MD5, disc/track number, title, then
   duration (within the larger of `DuplicateDurationToleranceSeconds` and `SizeMatchPercentageThreshold` percent).
   Matches are graded
   exact, strong, probable or partial and grouped, so three copies form one group. The same folder loaded twice
   (overlapping libraries) is compared once. Fuzzy names, edition-text stripping and partial (unequal track count)
   matches are opt-in settings.
2. Before matching, menu option 3 lists all configured and discovered catalogs. It checks ready, complete catalogs by
   default when their collection is enabled; other catalogs remain visible with a reason but cannot be selected.
   Toggle any set of ready collections and run matching without rescanning. After another option 2 scan, return to
   option 3 to refresh the list.
3. Candidate pairs are re-probed. A numbered album recap and track-by-track comparison show why each pair matched,
   coverage, edition/release tags, format/resolution, durations and differences, missing/added tracks and full differing
   tags. Stored hashes, artwork and integrity results are clearly scan-only; changed files prompt a rescan warning.
   Unknowns are not proof of equality, and higher bitrate/resolution/size does not prove better source quality.
   Duplicate matching performs no new signal-quality analysis or automatic keep/delete recommendation.
4. Menu option 3 opens one matching group at a time and waits: Enter continues; `STOP` finishes. Choose an album number,
   then confirm the displayed paths with `COPY`, to copy that entire album folder (including artwork and subfolders)
   under `OutDirectory/quarantine`. All files are copied and verified byte-for-byte, also across drives; the source
   album is never changed or deleted. A unique destination and `move.json` receipt are retained. Direct match
   relationships are shown, and a selection that disconnects the remaining group is refused. Later pairs involving a
   quarantined folder are skipped. After deleting reviewed originals yourself, rerun option 2 to refresh the
   scan; option 4 reimports current albums but does not purge absent albums from an existing database.
   Library roots, linked/nested pairs and unsafe output overlap cannot be quarantined.
   The `duplicates` command stays noninteractive/read-only and opens folders only with `--open`. Use
   `--report <new file>` to write a JSON report of groups, evidence, track pairings and optional structured current
   metadata/folder snapshots with separately labelled scan-time artwork/tag/hash evidence. Recursive snapshots add
   nested CD/bonus metadata and current SHA-256 for non-audio companions without changing duplicate matching.
   Reports must be outside source
   libraries; legacy input without library-root metadata cannot be reported.

<h3>Legacy interactive menu (no arguments):</h3>
The compact menu shows numbered actions; selecting one displays its input, output and file changes. Enter one number and
press Enter; invalid input is retried, `0` exits, and end-of-input exits without running an action.
Option `5` is explicitly unavailable: scan with `2`, then import into SQLite with `4`.
Option `1` writes to `OutDirectory\normalized-flac\<mediaName>` and leaves the source tree untouched.
It uses `Tools.FFmpeg.Flac` (default 16-bit / 44.1 kHz with triangular dithering; see [FLAC output options](#flac-output-options)), maps tags and supported embedded pictures,
archives original native FLAC metadata in `<filename>.flac.flac-metadata` sidecars when
`MetadataSidecars.ConvertToFlac` is `optional` or `required` (default `disabled`), and keeps every written
folder complete: other regular files there, including MP3 beside converted tracks, are copied unchanged, as are
folders without audio (artwork, scans, empty folders). A folder whose subtree contains audio but nothing to
convert is skipped entirely and listed in `conversion-audit.json`; a library without conversions produces only
that report. Folder names and relative paths stay intact. Existing outputs are rejected;
use explicit `convert --overwrite` to replace outputs, or `--update` to keep current ones and convert only new or
changed sources. When existing destinations alone block option 1 or 6, the preview offers `UPDATE` for that run.
No active libraries is an error. `<mediaName>` defaults to the source folder name.
Selected actions show an operation preview with absolute configured input/output paths, input counts,
conversion quality/overwrite policies, and existing or duplicate destinations. Options `1`, `2`, `3`, `4`,
`6` and `7` require `RUN` after the preview (Enter/EOF cancels).
No catalog, conversion or repair output files/directories are written during preview. A scan preflight or discovery
failure attempts a diagnostic report in a safe system temporary directory. All active conversion libraries are planned
before execution, so a conflict in a later library prevents earlier libraries from being converted.
Conversion (option 1), catalog scanning (option 2) and repair (option 7) fail during preparation if the source
library contains any file or directory symlink/Windows reparse point; they neither follow nor silently skip links.
Option 2's separate recursion-depth limit still skips over-depth directories with a warning.
The prepared audio/companion lists, scan album batches and JSON input lists are reused for execution.
Scan previews discover albums without collecting track metadata until confirmed. Source quality/channel
checks remain part of conversion; counts and destination checks reflect preview-time file state.
Enter `?` at the selection prompt to see all action descriptions without scanning or writing.
At the preview confirmation, `BACK` returns to the menu and `EXIT` quits without starting the action.
Starting an action uses the same single `RUN` confirmation. Optional album quarantine copies during option 3 require a separate `COPY`.
Enter, unrecognized confirmation text or EOF still cancels and exits. Option numbers are unchanged.
Option `2` asks whether to export separate byte-exact native FLAC metadata archives; the configured default is
`ScanFlacMetadataArchives` (normally `false`). Enter keeps that default; `YES` or `NO` applies only to the current
operation. The preview states that previous manifest-owned archives are retired after a successful scan.
Finished manual actions report `Completed`, `Partially completed` or `Failed` (`Stopped by user` for an early duplicate-review stop), elapsed execution time,
output locations, completed work and copied files. Counts reflect successfully installed audio,
installed JSON batch files (not optional error reports), committed JSON database batches, or fully
processed duplicate pairs; they are not preview estimates. A failure stops at the first error (unless `ContinueOnError` is set) and
does not count unattempted work as failed or imply whole-operation rollback. Preflight failures state
that no action started; cancellation and Back/Exit do not print a success summary.
Option `6` prompts for MP3 VBR quality `0-9` (default `0`, highest quality), multichannel stereo
downmix (default `NO`) and overwrite (default `NO`) before preparing the preview. Enter keeps each
default; invalid values are retried, and `BACK`/`EXIT` or EOF cancels without conversion.
The final preview shows the selected settings and still requires `RUN`. Overwrite applies to MP3,
metadata sidecars and copied companions, never to source files. Settings are per operation and reset
to safe defaults when selecting option `6` again; they do not modify config.json.
Option `7` checks FLAC and MP3 files for common metadata defects (redundant ID3/APE tags, duplicate or empty tags,
wrong picture MIME types or FLAC picture dimensions/depth, invalid FLAC seek tables, ID3v2.3 encoding errors, and more). It writes repaired copies to
`OutDirectory\repaired-metadata\<mediaName>`, copying only affected folders and keeping other files unchanged. By default
the inferred audio range is copied unchanged, without decoding. At the menu prompt enter `CATEGORIES` to change this run's
checks before choosing overwrite or ID3v1 removal; normal answers still work. Audio integrity fixes change file bytes but
never decoded audio. Repair does not write to source files. Conflicting values, invalid comments, unsupported
ID3 layouts and unreadable files are left for manual review and listed in `repair-report.json`. Before `RUN`, option 7
shows counts by rule and prints the path to a searchable HTML preview with every planned change and unresolved finding,
grouped by issue with separate risks of leaving each finding unchanged or applying its fix. The preview is saved outside the source libraries;
cancelling leaves the preview but creates no `repaired-metadata` output. After execution, open the printed `repair-summary.html` path for a
searchable issue-first and album-folder view of installed changes, compatibility cautions and unresolved findings.
Nested output symlinks/junctions that redirect destinations are rejected and checked again before writes.
Redundant MP3 ID3v1 tags are kept unless removal is explicitly enabled, to
preserve compatibility with older players. Four workers inspect and stage files concurrently.

The console menu options are:

- `1` converts audio to FLAC in a separate output tree.
- `2` scans directories and creates JSON metadata files.
- `3` processes existing JSON files to find duplicate albums.
- `4` imports JSON files into the SQLite catalog.
- `5` is unavailable (see above).
- `6` converts active configured libraries from FLAC to MP3, writing to
   `OutDirectory\converted-mp3\<mediaName>` (defaults to the source folder name). It defaults to VBR quality 0,
   preserves metadata/companions, never changes sources, and rejects existing destinations or
   multichannel input unless overwrite or stereo downmix is explicitly enabled.
- `7` validates FLAC/MP3 metadata and optionally stream integrity and container structure into `OutDirectory\repaired-metadata\<mediaName>` without
   changing sources; it requires `RUN` after preview.
- `8` lists unfinished (paused or interrupted) work and offers resume, retry of failed items, or dismissal. The menu
   also lists unfinished work when it starts.

## Pause and resume

Convert, repair and scan runs are persistent jobs ([F-014](../docs/features/F-014-pause-resume.md)). Press Ctrl+C
once to pause after the current album/folder, twice to pause after the current item, and a third time to stop
immediately. A pause exits with code 3. The run also pauses automatically when the output drive disappears or has less
than 1 GiB free. If the process crashes or is killed, the job is reported as `interrupted`. Windows is kept awake while
a job runs.

```text
AudioLibraryToolkit jobs list              # unfinished jobs; --all adds jobs whose output lost its marker, --json for scripts
AudioLibraryToolkit resume <job-id>        # continue; finished items are kept, the active item is redone
AudioLibraryToolkit resume <job-id> --skip-suspect    # set aside items active during two abnormal stops
AudioLibraryToolkit resume <job-id> --accept-changes  # continue although output-shaping settings changed
AudioLibraryToolkit jobs retry <job-id>    # rerun only failed items (continue-on-error runs)
AudioLibraryToolkit jobs dismiss <job-id>  # forget a job; its output is left in place
```

Nothing is written to sources. A per-user registry lists jobs: `%LOCALAPPDATA%\AudioLibraryToolkit\jobs` on Windows,
else `$XDG_STATE_HOME/AudioLibraryToolkit/jobs` (or `~/.local/state/...`); set `AUDIOLIBRARYTOOLKIT_STATE_DIR` to
override. The crash-safe journal, job identity and lock of a convert or repair run live inside the output's
in-progress marker and are removed with it on completion.
Scans register their job before folder discovery and keep completed track records and batch checkpoints in job state,
including work from a partially processed album. Pause is checked during folder discovery, track collection and
metadata/decode work, not only between discovery batches. A resumed scan repeats folder/track inventory but reuses
valid saved records. Nothing replaces the previous catalog until the resumed scan finishes. Job-state write failures
are reported explicitly and stop new work.
Resume refuses to continue if an installed output was changed or the in-progress marker is missing.

## Interrupted conversion without a job

If conversion refuses an existing `.conversion-in-progress` marker, the error names the full affected path; when the
output belongs to an unfinished job, it also prints the `resume` command.
Wait if another conversion is still running. Otherwise use a new output root with `--output-dir <new-root>` (or
change `OutDirectory` for the interactive menu) to keep previous output intact. To reuse the old destination, inspect
its partial files/audit and manually archive the affected library folder outside source libraries, or delete only
that folder if its contents are no longer needed. Do not delete the entire output root or clear only the marker.
If the artifact is in the source, check whether a previous output was accidentally selected as input; the application
will not modify source-library artifacts.

## Build

CMake is the only build system for Windows and Linux; Ninja runs the builds and CTest runs the tests.
Run source-tree commands in this guide from the repository root, one level above this directory.
No Node.js, npm, frontend sources or graphical environment are required.
In Visual Studio, open the repository folder (File > Open > Folder) and choose a Windows preset; Visual Studio
reads `CMakePresets.json` directly, so no solution or project files are kept.

Initialize submodules (`git submodule update --init --recursive`) and install CMake 3.28+, Ninja, Python 3.12+
and a C++20 toolchain. CMake fetches the pinned TagLib revision for audio metadata. Each build checks GitHub
for a newer stable TagLib release and reports one if available; the pin is never changed automatically. If the
check cannot reach GitHub, it reports that the check was unavailable and the build continues. The check reports
its own status, not the result of the entire build: immediately after the build, check `echo %ERRORLEVEL%` in
Command Prompt or `$LASTEXITCODE` in PowerShell; zero means success.
Each build also reports the versions of the selected external dependencies, including the FFmpeg headers and build
tool, TagLib, CLI11, spdlog, fmt, SQLite, RapidJSON, utfcpp and optional ZLIB.

On Windows, use an x64 Visual Studio Developer PowerShell/Command Prompt. On Linux, the supported baseline is
Ubuntu 24.04 x86_64 with GCC 13; install `patchelf` and pkg-config along with the build prerequisites.
Neither platform uses a system FFmpeg installation for the normal build or bundled runtime.

Before configuring, run `python tools\prepare_ffmpeg.py` (`python3 tools/prepare_ffmpeg.py` on Linux).
This developer/CI restore downloads the platform SDK pinned by `cmake/ffmpeg-lock.json`, verifies its SHA-256 and
extracts it under ignored `external/ffmpeg/<build>/<platform>`. Git stores the lock/scripts, not binaries or a
new submodule. Subsequent runs verify and reuse the SDK; `--offline` also permits restoration from the cached
archive in `out/dependencies/ffmpeg`. `--verify-only` never downloads.
For another SDK location, restore with `--root <path>` and pass `-DFFmpeg_ROOT:PATH=<path>` to CMake (or set
`FFmpeg_ROOT` in the environment). It must contain the same verified locked SDK. A stale cache pointing to an old
SDK fails with setup instructions rather than falling back to PATH.

Configure, build and test using the matching preset:

```text
cmake --preset windows-debug
cmake --build --preset windows-debug --parallel
ctest --preset windows-debug
```

Use `linux-debug` on Linux; `windows-release` and `linux-release` select Release builds. Build output is
isolated under `out/build/<preset>`. To stage a Windows build, run `cmake --install out\build\windows-debug`;
on Linux, run `cmake --install out/build/linux-debug`. Add `--prefix <directory>` to choose another location.
Installation includes the matching FFmpeg tools and runtime: DLLs beside the Windows executables, or private
libraries under `lib/AudioLibraryToolkit` on Linux.
For Windows Debug, run `out\build\windows-debug\AudioLibraryToolkit\AudioLibraryToolkit.exe`.
Existing build directories may still contain obsolete executables under `FlacConvert`.

The root VS Code workspace provides a Debug build task and launch configurations using these presets and the C/C++
extension. On Windows, start VS Code from an x64 Visual Studio developer environment so CMake can find MSVC.

## Bundled FFmpeg and packaging

Copy/extract the **whole installed package**, not just `AudioLibraryToolkit.exe` or the Linux executable.
End users do not install or download FFmpeg: it is already in the package and works offline within the supported
OS baseline. Application startup checks linked library versions and locations. If a required DLL/shared object is
absent, the OS loader may fail before an application diagnostic can appear.

`Tools.FFmpeg.Executable` defaults to `"bundled"`; omitted/empty values and legacy `"ffmpeg"` /
`"ffmpeg.exe"` values select the encoder beside the application. PATH and the working directory are not searched.
An explicit absolute executable path remains supported, with a warning that it opts out of bundled encoder-version
consistency; linked libraries still come from the application package. Other relative paths/bare names and invalid
types are rejected. Before actual encoding, the application checks the encoder identity and required capabilities.
The old `FLACSettings.ffmpeg_exe_name` alias remains readable and is moved into Tools by explicit migration.
Failure creates no conversion output and never falls back to a host encoder. Previews and no-encode operations
do not run encoder probes.

After a Release build, create a local development archive with:

```text
python tools\package_application.py --build-dir out\build\windows-release --development
```

Use the Linux paths/preset on Linux. The script performs a clean temporary install, checks the runtime, and creates
a named development-only ZIP/tar.gz under `out/packages`, including a file-hash manifest. Use `--output-dir` for
another destination; an existing runtime archive is never overwritten.

**Redistribution is currently blocked pending corresponding-source/licensing review.** Omitting `--development`
requires a reviewed, matching `cmake/ffmpeg-redistribution.json` and the recorded source companion archives.
Those archives are placed beside the runtime package; end users need not download them to run the app.
Before distribution, provide the exact application/FFmpeg/dependency sources, patches, build materials and required
notices, with clear source-download directions. A generic source link is insufficient.
See [third-party notices](../THIRD_PARTY_NOTICES.md) and [F-013](../docs/features/F-013-bundled-ffmpeg.md).
The lock guarantees identity, not indefinite upstream availability; retain approved SDK/source pairs in controlled
release storage outside Git. This does not certify identical encoded bytes across operating systems or CPUs.

## Configuration and first run

The application always prints the absolute configuration file path and tells you that the file can be opened and edited.
Without `--config`, the per-user file is:

| Platform | Configuration file |
|---|---|
| Windows | `%LOCALAPPDATA%\AudioLibraryToolkit\config.json` |
| Linux | `$XDG_CONFIG_HOME/AudioLibraryToolkit/config.json`, or `~/.config/AudioLibraryToolkit/config.json` |
| macOS | `~/Library/Application Support/AudioLibraryToolkit/config.json` |

The runtime defines a macOS configuration location, but the supplied CMake build presets currently target Windows
and Linux only.

On the first operational run with an interactive terminal, enter an output directory and an existing audio library
directory when prompted. Relative paths entered during setup are saved as absolute paths. The saved configuration
contains no preselected private paths. If input or output is not an interactive terminal, or input ends before setup
is complete (Ctrl+Z then Enter on Windows, Ctrl+D on Unix), the application creates an empty template and exits with
instructions to open and edit it. Existing configuration files are never overwritten by setup. An incomplete existing
file must be edited before the menu can start. `--help` and `--version` print the path without creating a config.

The required menu settings can also be edited manually; for example, on Windows:

```json
{
  "Library": {
    "OutDirectory": "E:\\AudioOutput",
    "MediaDirectoryList": [
      { "isActive": true, "mediaPath": "D:\\Music", "mediaName": "Music" }
    ]
  }
}
```

Replace these example paths with your own. The menu requires an output root and at least one active library.
Subcommands take their input as a positional argument; output-producing commands use `--output-dir` when supplied,
otherwise `OutDirectory`. `duplicates` does not require an output root. Pass `--config <file>` after a subcommand
to select an existing config instead; a missing explicit file is an error. The working directory and old shared
configuration locations such as `C:\ProgramData\AudioLibraryToolkit` are not searched automatically.

The first-run file is a copy of the commented default template `config.default.json`, which the build places beside
the executable and `cmake --install` places in `share/AudioLibraryToolkit`; its comments explain the additional
settings. If the template is missing or invalid, a warning is shown and built-in defaults are written instead. The
source copy is `AudioLibraryToolkit\config.default.json`.

Config `1.3.0` organizes settings by responsibility: **Library**, **Scan**, **Conversion**, **Repair**,
**Duplicates**, **Performance**, **Logging** and **Tools**. All duplicate-matching settings are together.
`Tools.FFmpeg` contains separate FLAC/MP3 output and resampler profiles, allowlisted advanced encoder maps,
metadata-probe budgets and analysis settings. FLAC defaults remain 44100 Hz/16-bit/triangular dither; MP3 defaults
remain VBR 0 and preserve 44100/48000 Hz. Rate, depth, compression and resampling can now be tuned without editing
code. Config `1.11.0` adds the FLAC rate/depth modes, channel, encoder, existing-FLAC, source, tag, cue and artwork
policies (see [FLAC output options](#flac-output-options)). Only approved format options are configurable: source/output paths, stream mapping, codecs, metadata
preservation, progress and strict repair safety cannot be overridden by arbitrary command lines.
See [F-007](../docs/features/F-007-configuration.md#ffmpeg-tuning) for every tuning field and allowed encoder map.
Desktop Settings exposes these groups and edits all source names, folders and active states; its operation source
selector lists every entry and disables inactive ones. A changed operation output root is only a runtime override.
The unused quality-metrics setting has been removed. `Conversion.ParallelJobs` (0-16, `0` automatic) and
`Conversion.ContinueOnError` (default `false`) set conversion concurrency and failure handling;
`Conversion.Playlists` (default `false`) writes a per-folder `.m3u8` playlist.
`Conversion.LossySources` (`skip`, `copy` or `transcode`; default `skip`) selects how MP3 conversion treats lossy sources.
`Conversion.ReplayGain` (`off`, `track` or `album`; default `off`) measures ReplayGain tags from the source for lossy targets.
`Conversion.SplitCueSheets` (default `false`) splits single-file albums described by a `.cue` sheet for lossy targets.
`Conversion.Presets` names reusable conversion bundles for `--preset` (see Conversion presets).

**After a toolkit upgrade**, run the installed script as the user whose settings you want to migrate:

```text
python bin\migrate_config.py --check
python bin\migrate_config.py
```

Use `bin/migrate_config.py` on Linux. `--check` does not write the config. Omit it to add missing
template keys and advance `Version` in one validated save; the original is kept as `config.json.bak`.
Existing choices (including arrays), unknown keys and existing comments are retained. Rerunning on a
complete, current file does nothing. Use `--config <file>` for a non-default configuration, or
`--backend <executable>` when running `tools/migrate_config.py` from a checkout. Migration does not
perform first-time setup or silently overwrite invalid or newer configs.

## Headless interface

Other applications can launch `AudioLibraryToolkit --worker` and exchange versioned UTF-8 JSON Lines over stdin/stdout.
The [worker protocol](../docs/api/worker-protocol-v1.md) defines operations, previews, configuration initialization,
explicit tag/quarantine/duplicate-move decisions, progress, errors and completion. Consumers must check the version/capability
handshake and must not parse informational console text as an API.

The executable and its native runtime dependencies can be installed and delivered independently. The internal
`AudioLibraryToolkitCore` static target is not an installed public SDK or stable C++ ABI; no public DLL/shared-library
SDK is currently provided. See [F-012](../docs/features/F-012-worker-interface.md) for interface acceptance checks.

## Design and feature documentation

`AudioLibraryToolkit\DESIGN.md` describes the application; `docs\features\index.md` lists its important features and
`docs\knowledge\index.md` records durable decisions and risks. Keep these current when material behaviour, contracts
or design change; routine edits do not need a documentation entry or change log.

Install the optional, warn-only reminder for this local repository with `python tools\install_doc_hook.py`. It refuses
to overwrite an existing hook; Git may share the hook with linked worktrees. Once committed, the pull-request workflow
also runs an advisory check. Neither reminder changes files or determines whether a change is important. For candidate
documents and structural warnings, use
`python tools\doc_impact.py --details` (add `--staged` for a commit or `--base <ref>` for committed changes).

<h2>Command-line usage</h2>

The executable supports explicit commands. Run `AudioLibraryToolkit --help` or append `--help` to a command for detailed
input, output, configuration, and example information.
Each invocation writes a session log under `%LOCALAPPDATA%\AudioLibraryToolkit\logs` on Windows or the platform
state directory elsewhere. Console output stays concise; `--log-level info|debug|trace` controls detail in the log
file, not console errors or application warnings. The configured `LogLevel` is the default file-log threshold. Structured conversion
audits and scan reports remain separate outputs. Logs can contain library paths and diagnostic metadata; inactive
session logs older than 30 days or beyond the 1 GiB retention limit are removed.
FFmpeg warnings, such as estimated MP3 duration, are file-only; errors and progress remain visible. Scan warnings
also remain in `scan-report.json`, and file-only messages respect the configured log threshold.
Destination conflicts show only summaries and resolution guidance on the console; full paths are written to the
session log when error-level file logging is enabled. No conversion or repair starts while destination conflicts
remain unresolved.

```text
AudioLibraryToolkit convert "D:\Music" --output-dir "E:\Converted"
AudioLibraryToolkit convert "D:\Music" --to mp3 --output-dir "E:\MP3"
AudioLibraryToolkit convert "D:\Music" --to mp3 --mp3-quality 2 --output-dir "E:\MP3"
AudioLibraryToolkit convert "D:\Music" --to opus --bitrate 128 --output-dir "E:\Portable"
AudioLibraryToolkit convert "D:\Music" --to aac --output-dir "E:\Portable"
AudioLibraryToolkit scan "D:\Music" --output-dir "E:\Catalog"
AudioLibraryToolkit scan "D:\Music" --full-rescan --tier integrity
AudioLibraryToolkit scan "D:\Music" --archive-flac-metadata
AudioLibraryToolkit duplicates "E:\Catalog\catalog-json\Music"
AudioLibraryToolkit duplicates "E:\Catalog\catalog-json\Music" --report "E:\Reports\duplicates.json"
AudioLibraryToolkit db import "E:\Catalog\catalog-json\Music" --output-dir "E:\Databases"
AudioLibraryToolkit repair "D:\Music" --output-dir "E:\Repaired"
AudioLibraryToolkit repair "D:\Music" --rules flac.duplicate-comments,mp3.redundant-id3v1
AudioLibraryToolkit repair "D:\Music" --dry-run --jobs 2
AudioLibraryToolkit repair "D:\Music" --remove-id3v1
AudioLibraryToolkit repair "D:\Music" --metadata-mode off --integrity-mode detect --container-mode detect --dry-run
AudioLibraryToolkit repair "D:\Music" --integrity-mode fix --rules flac.trailing-data
AudioLibraryToolkit repair "D:\Music" --integrity-mode fix --rules mp3.leading-data,mp3.trailing-data
```

`convert` writes FLAC files to a separate output tree and preserves source files. Sources below 16-bit or 44.1 kHz, or
whose required properties cannot be verified, are rejected and fail the command. AAC sources (`.m4a`) are exempt from
the bit-depth check because encoded AAC has no meaningful source PCM bit depth, but still require a verified rate of at
least 44.1 kHz; a warning notes that lossy-to-FLAC conversion cannot restore lost quality. Accepted audio is converted
with the configured FLAC profile (default 16-bit, 44.1 kHz with triangular dithering); `--flac-set Key=Value`
(repeatable, for example `--flac-set SampleRateMode=keep --flac-set Channels.Downmix=stereo`) overrides any
`Tools.FFmpeg.Flac` member for one run without touching the configuration file.
Existing destinations cause an error unless `--overwrite` is
specified; `--update` instead keeps destinations not older than their source (companions must also match in size)
and replaces older ones, never deleting outputs whose source was removed. `--jobs N` (0-16) sets parallel encodes
and `--continue-on-error` records failed files, converts the rest and exits 1 with audit status
`completed-with-errors`. `--playlists` (or `Conversion.Playlists`) writes a UTF-8 `<folder>.m3u8` with relative
entries in each output folder receiving audio; failed tracks are omitted. `scan` replaces the generated JSON output for that library only after a new scan completes. Incremental
scans reuse metadata when file path, size, and modification time are unchanged; pass
`--full-rescan` to force rereads. `--tier` accepts `catalog` (default), `integrity`, or `analysis`; configure the
menu/default tier with `ScanTier`. `CatalogExtensions` selects accepted scan formats; only FLAC and MP3 are enabled
by default. Set `JsonBatchTargetBytes` to a positive hard byte limit for JSON batching (default `0` disables it);
oversized albums split into track fragments, and a scan fails if a track cannot fit. Unlimited batches stream one
track record at a time. Successful scans also write `scan-manifest.json`, which protects the complete JSON batch set
with SHA-256. Separate byte-exact native FLAC metadata archives are disabled by default; enable them with
`ScanFlacMetadataArchives: true` or `scan --archive-flac-metadata`, and override an enabled setting for one run with
`--no-archive-flac-metadata`. Catalog JSON still contains extracted FLAC and MP3 tags in either mode, but not artwork
bytes or every original metadata block. When enabled, the manifest lists verified archives and unsupported formats;
when disabled, it records that no archives were made. A successful rescan retires previous manifest-owned archives
even when archiving is disabled; a failed scan preserves the previous set. Conversion sidecars are configured
separately by `MetadataSidecars`. Duplicate detection, database import, and incremental cache reuse validate the
manifest before using marked batches. `DecodeWorkers` caps the independent full-decode stage. `duplicates` reports matches without
opening folders; pass `--open` to open matched folders in Explorer. `db import` creates or updates a library-named
`catalog-v2.sqlite` database and leaves legacy `.db` files untouched. `repair` writes verified FLAC/MP3 copies to
`<output-root>\repaired-metadata\<input-folder-name>`; `--rules` limits it to listed rule ids (see `AudioLibraryToolkit repair --help`).
`--dry-run` prints a complete JSON report without writing repair output, and `--jobs` selects 1–16 workers
(default 4). Normal session logs still apply. `--metadata-mode` and `--integrity-mode` accept `off`, `detect` or
`fix`; `--container-mode` and `--decode-mode` accept `off` or `detect`. Optional `RepairCategories` configuration
uses the keys `metadata`, `integrity`, `container`, `decode` (defaults `fix`, `off`, `off`, `off`).
Explicit per-run fields override only those configured fields. Structural detection does not decode. Every stream edit
requires strict PCM verification even when `--decode-mode off`. MP3 leading/trailing unframed bytes may be removed only
when exact frame boundaries and unchanged decoded PCM are proven; recognized ID3v1/APE trailers are preserved, and a
leading Xing/Info/VBRI carrier is review-only. Other MP3 stream anomalies remain diagnostic-only.
See [F-011](../docs/features/F-011-metadata-repair.md) for proof limits and reports.

### FLAC output preservation

`convert --output-dir` is a **base root**, matching the manual menu: output is
`<root>\<normalized-flac|converted-mp3>\<input-folder-name>` (manual libraries may use their configured name).
For example, `convert D:\Music\AlbumA --output-dir E:\Converted --to flac` writes
`E:\Converted\normalized-flac\AlbumA`. Relative paths inside the library are retained.

Both manual option `1` and explicit `convert --to flac` use the same folder planning and installation path.
All libraries are checked before manual execution; source/output overlap, duplicate destinations and existing
outputs block the run. Files are processed sequentially and stop at the first error. Completed outputs remain;
the source tree is never modified. Manual overwrite is disabled; explicit `--overwrite` only replaces outputs.

Tags and supported attached pictures are mapped into FLAC without image re-encoding. When enabled by the
`MetadataSidecars` policy, native FLAC inputs also produce `<filename>.flac.flac-metadata`: the same
byte-preserving original metadata archive used by MP3.
This retains repeated comments, application blocks, cue sheets, original chapters and unsupported pictures
even if FFmpeg cannot embed them faithfully. Picture dimensions and mapped tags can be normalized.
Original seek tables, checksums and technical fields in the sidecar describe the source, not the new
audio at the configured output rate/depth; they must not be inserted blindly into the converted FLAC.
Non-FLAC inputs rely on FFmpeg tag/picture mapping and do not produce this native-FLAC sidecar.

Sidecars are configured in `config.json`:

```json
"Conversion": {
  "MetadataSidecars": {
    "Format": "binary",
    "ConvertToFlac": "disabled",
    "ConvertToMp3": "disabled"
  }
}
```

`Format` is `binary` (`.flac-metadata`) or `json` (`.flac-metadata.json`: readable tags/streams/chapters in the
scan-JSON shape plus the exact archive as Base64; only the archive is verified). Each target policy is
`disabled` (never written), `optional` (written by default; the menu asks, CLI `--no-metadata-sidecar` turns it off)
or `required` (always written; `--no-metadata-sidecar` is an error); both default to `disabled`. The sample
`config.json` uses `//` comments, accepted by the config loader, to explain these choices. Without a sidecar,
metadata the output cannot carry (application blocks, repeated tags, unsupported pictures, etc.) stops the
conversion instead of being lost, unless a tag-issue choice for MP3 (see FLAC to MP3) explicitly discards it.
Scan, duplicates and database import are unaffected.
Every regular file not selected for FLAC conversion in a written folder is copied unchanged, including MP3, AAC,
Ogg and other unsupported audio beside converted tracks. Folders without audio, including empty folders, stay with
their written parent. Converted
sources are represented by their new `.flac` files, not additional copies of their original audio containers.
Cue sheets/playlists are not rewritten and may still refer to old names or source audio properties, except that
`Tools.FFmpeg.Flac.Cue` can embed a sheet into the FLAC or split a single-file album (see FLAC output options).
Native metadata sidecars do not contain audio or restore precision lost through resampling/dithering.

A folder whose source subtree contains audio but no file to convert (for example an MP3-only album) is skipped
entirely, so the output never holds a partial copy of an untouched album. Only the topmost such folder is listed
in the audit's `skippedUnchangedDirectories`, with its file and audio counts. A library without conversions writes
only `normalized-flac\<mediaName>\conversion-audit.json` listing `"."`. Because the rule is per folder, an MP3-only `CD2` beside a
converted `CD1` is skipped. Directory symlinks/junctions, broken links and special filesystem entries fail FLAC
planning explicitly, including inside a subtree that would otherwise be skipped. Regular-file symlinks and other
reparse points are rejected too; links are neither followed nor materialized as file contents.
Explicit `--overwrite` replaces existing targets; unrelated existing output files (including folders that are now
skipped) are retained, so this is not a directory-mirroring/delete operation.
MP3 conversion keeps its narrower policy: FLAC and other lossless sources are converted, lossy audio (for example
AAC) follows `Conversion.LossySources` (skipped by default), and empty/copy-only trees are not exported.

### Preservation audit and incomplete output

Before installation, conversions compare observed tags (including native FLAC comment multiplicity),
attached picture payloads/descriptors, chapters and opaque FLAC metadata. Required metadata archives are
verified byte-for-byte against the original. Companion files are compared byte-for-byte before installation.
Each installed audio file logs a compact summary and resource differences, without dumping tag values.
During conversion, one updating line shows overall installed-file progress across the selected libraries and
the current track's encoding percentage, then verification/installation stages. Long filenames are clipped
instead of wrapping; redirected output uses periodic snapshots. Unchanged tag-key aliases and selected tag fixes
are kept in the session log and audit rather than repeated as console warnings.
`conversion-audit.json` in the library output contains per-file installation states, resource classifications,
counts and the actual output location. Unattempted files are listed explicitly. For FLAC, unchanged file copies
include unsupported audio; `skippedUnchangedDirectories` lists folders omitted because they contain audio but nothing
to convert. Root-relative `"."` identifies the library folder itself.

`Preserved` means observed fields match; `Normalized` identifies changed representations;
`SidecarOnly` means the original is retained in a verified archive; `MissingOrChanged` identifies loss;
`NotVerified` identifies inspection limitations; `SourceOnly` identifies source technical data such as seek
offsets/checksums that cannot describe transformed audio. ReplayGain/R128 tags may be stale after conversion.
Normalization and archive-backed metadata omissions warn; supported picture payload loss, missing unarchived
resources, failed archive verification, copy errors and installation/report errors stop the run.
Non-FLAC opaque metadata cannot be completely audited; mapped fields are checked but that limitation is reported.

Only library folders **created by the current execution** are renamed on failure, with prefixes
`ERROR_AUDIO_`, `ERROR_PRESERVATION_`, `ERROR_COPY_`, `ERROR_IO_` or `INCOMPLETE_`.
Existing folders stay in place; completed libraries stay unchanged. Name collisions receive numbered suffixes.
Rename failures are logged with the unchanged location. Failure reports and completed outputs are retained.
The reserved `.conversion-in-progress` marker directory is removed only after all planned output and the final
report are complete. A crash/power loss cannot run renaming cleanup, so this marker identifies unfinished output.
A pause keeps the marker and the folder name so `resume` can continue. Otherwise, existing markers block reuse: inspect
the report/output and move the incomplete tree or explicitly remove the marker before retrying. Reports require `--overwrite` when reusing completed output. Source files bearing either reserved
state filename at the library root block preflight, before any output is created.

### FLAC output options

`Tools.FFmpeg.Flac` (config 1.11.0) defaults to the previous behaviour: 16-bit, 44.1 kHz, triangular dither, FFmpeg's
default compression level, lossy audio copied beside the output. Everything below is optional; Desktop Settings has a
"FLAC output" tab with the same groups, and the Desktop Convert form can override them for one session.

| Group | Keys | Choices |
|---|---|---|
| Sample rate | `SampleRateMode`, `SampleRateHz` | `fixed` (always the rate), `keep`, `cap` (never above), `family` (keep the 44.1 or 48 kHz family, highest rate not above `SampleRateHz`) |
| Bit depth | `BitDepthMode`, `BitsPerSample` | `fixed` 16 or 24, `keep`, `cap` |
| Channels | `Channels.Downmix`, `MatrixEncoding`, `CenterMixLevel`, `SurroundMixLevel`, `LfeMixLevel`, `AssumeLayout` | `keep` or `stereo`; optional Dolby/DPLII matrix; layout relabel |
| Encoder | `CompressionLevel`, `Encoder.FrameSize`, `ExtraEncoderOptions`, `Resampler.*` | compression -1..12, frame size 0 or 16-65535 |
| Existing FLAC | `ExistingFlac` | `reencode`, `copy-matching` (copy FLAC already at the target format), `keep-format` (recompress, keep rate/depth/channels) |
| Sources | `Sources.ExtraFormats`, `LossySources`, `Hdcd`, `RemovePreEmphasis`, `Dsd*` | extra lossless extensions confirmed by a probe; `copy` or `skip` lossy files |
| Tags | `Tags.NormalizeKeys`, `EncoderTag`, `ReplayGain` | uppercase keys; remove encoder tag; keep, strip or recompute track/album ReplayGain |
| Cue sheets | `Cue` | `keep` (companion only), `embed` (CUESHEET tag, `.cue` still copied), `split` (one `NN - Title.flac` per track) |
| Artwork | `Artwork.MaxSize`, `JpegQuality`, `FrontCoverOnly`, `EmbedFolderArt` | resize, keep one picture, or embed a `cover`/`folder`/`front`/`albumart` image file for tracks that have no picture |

Sidecars remain `Conversion.MetadataSidecars`. Seek tables and padding are not configurable: FFmpeg's FLAC muxer
always writes the MD5 and an 8 KiB padding block and writes no seek table. A run's overrides come from
`--flac-set Key=Value` (CLI) or the worker `flac` object; unknown keys or invalid values reject the run and are recorded as
`flacOverrides` in `conversion-audit.json`. `ExistingFlac: copy-matching` skips encoder settings for copied files
(tag options still apply) and is disabled by the artwork options. With `Sources.LossySources: skip` even lossy `.m4a`
files are listed in `skippedAudio`. `Tags.EncoderTag: remove` leaves a minimal `Lavf` vendor string. `NormalizeKeys`
uppercases keys through TagLib. Lossy audio other than AAC `.m4a` is never transcoded to FLAC (`.m4a` is converted as
before unless `LossySources` is `skip`). HDCD and de-emphasis handling are opt-in.
ReplayGain may differ slightly when HDCD or downmix changes the decoded audio.
See [F-007](../docs/features/F-007-configuration.md) for the precise ranges.

### FLAC to MP3

`--to mp3` converts native FLAC files and other lossless sources (WAV/AIFF PCM, ALAC, APE, WavPack, TTA, DSD and
similar, identified by probing the codec) using **libmp3lame**, with configured VBR quality 0 by default.
`Tools.FFmpeg.Mp3.VbrQuality` controls the default quality/size tradeoff; `--mp3-quality 0..9` overrides it
for a run. Larger numbers mean lower quality.
The FFmpeg executable must include the `libmp3lame` encoder. Lossy sources (for example AAC `.m4a`, MP3, Ogg
Vorbis, Opus) follow `Conversion.LossySources`, overridden per run by `--lossy-sources skip|copy|transcode`:
`skip` (default) lists them in the audit's `skippedAudio`; `copy` copies them unchanged (verified byte-for-byte,
listed in `copiedLossyAudio`) so an album stays complete; `transcode` re-encodes them to MP3 with a lossy-quality
warning, except that MP3 sources are copied rather than re-encoded. A folder whose lossy audio is copied or
transcoded is no longer omitted as having nothing to convert. Embedded artwork is copied unchanged unless
`Tools.FFmpeg.Mp3.MaxArtworkSize` (or `--max-artwork-size N` per run) is above 0: pictures larger than N pixels on
either side are then scaled to fit (aspect ratio kept; PNG stays PNG, others become JPEG at `ArtworkJpegQuality`)
and reported as `Normalized` in the audit; smaller pictures stay byte-identical. `Conversion.ReplayGain` (or
`--replaygain off|track|album`) measures each source's loudness (ReplayGain 2.0, -18 LUFS reference) and writes
track tags, plus album tags per source folder in `album` mode, replacing any source ReplayGain/R128 tags; `off`
copies source tags. `--update` does not retag up-to-date files; use `--overwrite` to retag them.
`Conversion.SplitCueSheets` (or `--split-cue`/`--no-split-cue`) cuts a single-file album - one audio file named by
the `FILE` line of a `.cue` sheet in the same folder - into one output per track named `NN - Title`, tagged from the
cue sheet (title, performer, album, date, genre, disc, track n/total; artwork kept) and listed in the folder playlist;
the `.cue` is not copied and no metadata sidecar is written for the tracks. A sheet that cannot be parsed or matched
is logged and the album is converted as one file. FLAC output never splits. Tags of non-FLAC sources are read through
TagLib; `.flac-metadata` sidecars apply only to FLAC sources. The default `--to flac` and legacy menu retain their
existing FLAC conversion behavior.

MP3's default profile keeps 44.1/48 kHz source rates; other accepted rates are resampled to 48 kHz.
`Tools.FFmpeg.Mp3` can choose another supported rate, fallback and resampler, independently of FLAC settings and
without first reducing source depth to 16-bit. The minimum source-quality rule still applies. Mono/stereo are retained;
multichannel inputs fail unless `--downmix-to-stereo` explicitly permits a logged stereo downmix.

### Opus and AAC

`--to opus` writes Ogg Opus (`.opus`, libopus, always 48 kHz) and `--to aac` writes AAC-LC in `.m4a` (FFmpeg's native
`aac` encoder; 44.1/48 kHz kept, other rates resampled to `FallbackSampleRateHz`). Both accept the same lossless inputs,
`--lossy-sources`, `--replaygain` and `--downmix-to-stereo` as MP3. Bitrate comes from `Tools.FFmpeg.Opus.BitrateKbps`
(default 160) or `Tools.FFmpeg.Aac.BitrateKbps` (default 256); `--bitrate N` overrides it for one run (Opus 6-510,
AAC 32-512) and is rejected for FLAC/MP3, as `--mp3-quality` is for Opus/AAC. Up to 8 channels are kept unless
downmixed. Tags and pictures are written through TagLib (Vorbis comments and `METADATA_BLOCK_PICTURE` for Opus, MP4
atoms and `covr` for AAC); `MaxArtworkSize` applies only to MP3. ReplayGain writes `R128_TRACK_GAIN`/`R128_ALBUM_GAIN`
(Q7.8, -23 LUFS reference) for Opus and `REPLAYGAIN_*` tags for AAC. Sidecars follow
`MetadataSidecars.ConvertToOpus`/`ConvertToAac`.

### Conversion presets

`Conversion.Presets` maps a name (1-40 letters, digits, `-`, `_` or `.`) to a `Target` and optional `Mp3Quality`,
`BitrateKbps` (Opus/AAC), `MaxArtworkSize` (MP3), `DownmixToStereo`, `ReplayGain` and `LossySources` (lossy targets).
The defaults are `portable-mp3` (MP3 V2, 600 px artwork, stereo), `phone-opus` (Opus 128 kbit/s, stereo) and
`apple-aac` (AAC 256 kbit/s); all three write album ReplayGain. `convert <input> --preset phone-opus` uses the preset's target and values; any
option given on the command line wins, and `--to` must match the preset's target. A `Presets` object in the file
replaces the defaults as a whole, so removing a preset removes it.

Standard and custom tags, chapters and supported embedded pictures are mapped to **ID3v2.4**.
Pictures are copied without image re-encoding, including their types/descriptions. Xing/LAME timing
information remains enabled for seeking and gapless playback. Unsupported pictures remain in the
sidecar, rather than being silently discarded. Not every player displays every ID3 field or multiple pictures.

Before conversion, MP3 runs detect **tag issues**: empty values, numeric ID3v1 genres (`17`), values containing NUL,
FLAC-only blocks (application, cue sheet, seek table; ignored with a sidecar, like empty values) and ReplayGain tags.
The menu asks once per issue type after the preview, with the recommended fix first (Enter): for example map `17` to
`Rock`, drop empty values, split NUL values, discard FLAC-only blocks or keep ReplayGain; you can also skip the
affected files or stop. The CLI cannot ask, so by default it stops before writing and prints a summary. Set
`"TagIssueResolution": "auto"` in `config.json` to always apply the recommendations. Choices change only the MP3 tags,
never the source, and are recorded in `conversion-audit.json` (`tagIssueResolutions`, `skippedByTagIssue`).

When `MetadataSidecars.ConvertToMp3` is `optional` or `required` (the default is `disabled`, see above), each
MP3 has a `<filename>.mp3.flac-metadata` sidecar (binary, or JSON per `MetadataSidecars.Format`): the original
FLAC marker and every
metadata block, byte-for-byte, plus leading ID3 and recognized trailing APE/ID3v1 tags when present.
It preserves repeated Vorbis comments, vendor data, application blocks, cue sheets, seek tables and
all picture payloads that ID3 or FFmpeg cannot faithfully represent. This is **not playable audio** or
a metadata description of the MP3: source checksums, offsets, ReplayGain values and technical fields
refer to the original FLAC. It cannot restore audio lost through MP3 encoding. Keep it with the MP3;
no metadata restore command is currently provided. Ogg FLAC and headerless FLAC fail explicitly.

Non-audio companion files (artwork, booklets, cue sheets, etc.) are copied unchanged with relative paths
preserved. Folders whose audio contains no FLAC (for example MP3-only albums) are omitted entirely, including
their artwork and booklets, and listed in `conversion-audit.json` under `skippedUnchangedDirectories`.
Copied cue sheets/playlists are not rewritten and may still name the original FLAC files.
Metadata preservation, copying, encoding or output-verification failures fail the command and are logged.
Existing MP3, sidecar or companion destinations require `--overwrite`. Installation protects existing
files until conversion succeeds and restores the previous sidecar if MP3 installation fails; a folder
batch is not an all-or-nothing transaction. Sources are never changed.

Programmatic use reuses the existing task lifecycle:

```cpp
ConversionOptions options{ AudioTarget::Mp3, 0, false };
MediaConversionTask task(sourceFlac, targetMp3, uniqueTemporaryMp3, false, options);
if (task.Run() != 0 || task.PostRun() != 0) {
    // Handle the logged conversion/installation failure.
}
```

Use distinct source/target paths and an unused temporary filename ending in `.mp3`, in the destination
directory. `PostRun()` installs the MP3 and sidecar. The folder API accepts the same `ConversionOptions`
as its fourth argument. Options default to FLAC for existing callers.

Metadata design references: [FLAC format (RFC 9639)](https://www.rfc-editor.org/rfc/rfc9639.html),
[FFmpeg MP3 muxer](https://ffmpeg.org/ffmpeg-formats.html#mp3), and the official FFmpeg
[ID3 writer](https://github.com/FFmpeg/FFmpeg/blob/master/libavformat/id3v2enc.c).

CTest registers the native regression checks and the generated-fixture Python integration suite. On Windows, to run
the Python suite directly:

```text
python tests\audio_library_integration.py --converter out\build\windows-debug\AudioLibraryToolkit\AudioLibraryToolkit.exe --ffmpeg out\build\windows-debug\AudioLibraryToolkit\ffmpeg.exe --ffprobe out\build\windows-debug\AudioLibraryToolkit\ffprobe.exe
```

`Tools.FFmpeg.Executable` follows the bundled/absolute-override policy above. Old ignored FFmpeg argument strings may
remain in migrated files but are not runtime overrides; use the typed `Tools.FFmpeg` profiles instead.
Library output filenames are generated from `mediaName`; old `resultPath` and `dbPath` fields
are not read.

On Windows, the executable opts into long-path handling. For application-wide support, enable the operating system's
**Enable Win32 long paths** policy; setup and configuration loading also use extended Windows paths where needed.
The filesystem's per-component filename limit still applies. Command-line and configuration paths are interpreted as
UTF-8, then passed to Windows file APIs as native wide paths.

## Licence

The project source is licensed under [GPL-3.0-or-later](../LICENSE). Dependencies have separate licences; see
[THIRD_PARTY_NOTICES.md](../THIRD_PARTY_NOTICES.md). In particular, binary distributors must review the selected
FFmpeg build and its corresponding-source and third-party licence obligations; these notices alone do not establish
distribution compliance.
