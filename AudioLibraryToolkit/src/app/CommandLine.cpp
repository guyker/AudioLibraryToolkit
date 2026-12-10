#include "CommandLine.h"
#include "RepairRules.h"
#include "RunLogging.h"
#include "CatalogExtractionSelection.h"

#include <CLI/CLI.hpp>

#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <set>

namespace
{
constexpr const char* kVersion = "1.0.0";

bool isBlankPath(const std::string& value)
{
    return std::ranges::all_of(value, [](unsigned char ch) { return std::isspace(ch) != 0; });
}

rapidjson::Value flacOverrideValue(const std::string& key, const std::string& text,
    rapidjson::Document::AllocatorType& allocator)
{
    if (key == "ExtraFormats") {
        rapidjson::Value list(rapidjson::kArrayType);
        std::size_t start = 0;
        while (start <= text.size()) {
            auto end = text.find(',', start);
            if (end == std::string::npos) end = text.size();
            auto item = text.substr(start, end - start);
            start = end + 1;
            const auto first = item.find_first_not_of(" \t");
            if (first == std::string::npos) continue;
            item = item.substr(first, item.find_last_not_of(" \t") - first + 1);
            list.PushBack(rapidjson::Value(item.c_str(), allocator), allocator);
        }
        return list;
    }
    if (key != "AssumeLayout" && !text.empty()) {
        if (text == "true" || text == "false") return rapidjson::Value(text == "true");
        char* end = nullptr;
        errno = 0;
        const auto integer = std::strtoll(text.c_str(), &end, 10);
        if (*end == '\0' && errno == 0) return rapidjson::Value(static_cast<std::int64_t>(integer));
        errno = 0;
        const auto real = std::strtod(text.c_str(), &end);
        if (*end == '\0' && errno == 0 && std::isfinite(real)) return rapidjson::Value(real);
    }
    return rapidjson::Value(text.c_str(), allocator);
}

// Builds the session FLAC override document from repeated Key=Value assignments. Names follow the
// Tools.FFmpeg.Flac layout (Channels.Downmix=stereo); the values are validated when the conversion is prepared.
std::string flacOverridesFromAssignments(const std::vector<std::string>& assignments)
{
    rapidjson::Document document;
    document.SetObject();
    auto& allocator = document.GetAllocator();
    for (const auto& assignment : assignments) {
        const auto equals = assignment.find('=');
        if (equals == std::string::npos || equals == 0) {
            throw CLI::ValidationError("--flac-set expects Key=Value, got '" + assignment + "'");
        }
        std::vector<std::string> segments;
        for (std::size_t start = 0; start <= equals;) {
            auto end = assignment.find('.', start);
            if (end == std::string::npos || end > equals) end = equals;
            segments.push_back(assignment.substr(start, end - start));
            start = end + 1;
        }
        if (std::ranges::any_of(segments, [](const std::string& segment) { return segment.empty(); })) {
            throw CLI::ValidationError("--flac-set has an empty name segment in '" + assignment + "'");
        }
        rapidjson::Value* node = &document;
        for (std::size_t i = 0; i + 1 < segments.size(); ++i) {
            auto member = node->FindMember(segments[i].c_str());
            if (member == node->MemberEnd()) {
                node->AddMember(rapidjson::Value(segments[i].c_str(), allocator),
                    rapidjson::Value(rapidjson::kObjectType), allocator);
                member = node->FindMember(segments[i].c_str());
            }
            else if (!member->value.IsObject()) {
                throw CLI::ValidationError("--flac-set '" + assignment + "' conflicts with another assignment");
            }
            node = &member->value;
        }
        const auto existing = node->FindMember(segments.back().c_str());
        if (existing != node->MemberEnd()) {
            if (existing->value.IsObject()) {
                throw CLI::ValidationError("--flac-set '" + assignment + "' conflicts with another assignment");
            }
            node->RemoveMember(existing);
        }
        node->AddMember(rapidjson::Value(segments.back().c_str(), allocator),
            flacOverrideValue(segments.back(), assignment.substr(equals + 1), allocator), allocator);
    }
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    document.Accept(writer);
    return buffer.GetString();
}

const std::string kConfigurationHelp =
    "Configuration keys (CLI input and output paths override the configured paths):\n"
    "  Version (string): configuration template revision, managed by migration; --version reports the executable version.\n"
    "  OutDirectory (path): required output root unless --output-dir is supplied.\n"
    "  Catalog.DatabasePath (string, default empty): shared SQLite catalog path; empty selects per-user storage.\n"
    "  Catalog.StorageKind (string, default auto): refuse network or unclassified catalog storage.\n"
    "  Settings are grouped under Library, Scan, Conversion, Repair, Duplicates, Performance, Logging and Tools.\n"
    "  The property names below belong to their functional group; legacy flat files are still accepted.\n"
    "  Tools.FFmpeg.Executable (default bundled): bundled encoder or an absolute external executable; no PATH lookup.\n"
    "  Tools.FFmpeg.Flac: SampleRateMode (fixed|keep|cap|family) + SampleRateHz (44100), BitDepthMode (fixed|keep|cap) + BitsPerSample (16 or 24),\n"
    "    Channels (Downmix keep|stereo, MatrixEncoding, mix levels, AssumeLayout), CompressionLevel (-1 default, or 0-12), Encoder.FrameSize,\n"
    "    ExistingFlac (reencode|copy-matching|keep-format), Sources (ExtraFormats, LossySources, Hdcd, RemovePreEmphasis, Dsd*),\n"
    "    Tags (NormalizeKeys, EncoderTag, ReplayGain), Cue (keep|embed|split) and Artwork (MaxSize, JpegQuality, FrontCoverOnly, EmbedFolderArt);\n"
    "    convert --flac-set Key=Value overrides any of them for one run.\n"
    "  Tools.FFmpeg.Mp3: SampleRateHz (0 preserves 44100/48000), FallbackSampleRateHz (48000), VbrQuality (0-9),\n"
    "    MaxArtworkSize (0 keeps original artwork, or 64-8192 px), ArtworkJpegQuality (1-31, default 2).\n"
    "  Tools.FFmpeg.Opus: BitrateKbps (160, 6-510), Vbr (on|constrained|off), CompressionLevel (0-10, default 10); always 48 kHz.\n"
    "  Tools.FFmpeg.Aac: BitrateKbps (256, 32-512), SampleRateHz (0 preserves 44100/48000), FallbackSampleRateHz (48000).\n"
    "  Each format has Resampler: Engine (swr|soxr), DitherMethod, FilterSize, PhaseShift,\n"
    "    LinearInterpolation, ExactRational, Cutoff and Precision. See the commented template for defaults.\n"
    "  FLAC and MP3 have ExtraEncoderOptions: allowlisted integer encoder settings, never arbitrary command arguments.\n"
    "  Tools.FFmpeg.Analysis.SilenceThresholdDbfs (-60): sample threshold for leading/trailing silence.\n"
    "  Tools.FFmpeg.Analysis.TruePeak (true): EBU R128 true-peak measurement in analysis scans.\n"
    "  Tools.FFmpeg.Probe: SizeBytes (10485760), AnalyzeDurationMicroseconds (5000000) for library metadata probes.\n"
    "  Paths, mapping, format identity, metadata preservation, safety and progress remain application-owned.\n"
    "  MediaDirectoryList (array): legacy menu libraries; subcommands use positional input paths instead.\n"
    "    isActive (bool, default true), mediaPath (path), mediaName (string, defaults to the path's folder name): legacy menu properties.\n"
    "  MetadataSidecars.Format (binary|json|both, default binary): original FLAC metadata sidecar written next to converted audio as .flac-metadata, readable .flac-metadata.json, or both.\n"
    "  MetadataSidecars.ConvertToFlac / ConvertToMp3 / ConvertToOpus / ConvertToAac (disabled|optional|required, default disabled): sidecar policy per conversion target; optional runs may turn sidecars off (menu prompt or --no-metadata-sidecar), required runs reject that request; convert --metadata-sidecar none|binary|json|both chooses the format for one run. Without a sidecar, metadata the output cannot carry stops the conversion.\n"
    "  RepairCategories: metadata (default fix) and integrity (default off) accept off|detect|fix; container and decode accept off|detect (default off). Repair mode options override individual configured categories for one run.\n"
    "  LogLevel (integer 0-6, default 1): detailed session-log threshold (trace, debug, info, warn, err, critical, off); console output remains concise.\n"
    "  UseAsyncMetadataReads (bool, default true): parallel TagLib metadata reads while scanning; legacy UseAsyncFFmpegCalls is also accepted.\n"
    "  Incremental (bool, default true): reuse metadata records when path, size and modification time are unchanged.\n"
    "  ScanFlacMetadataArchives (none|binary|json|both, default none; legacy false/true mean none/binary): original FLAC metadata archive format offered by the interactive catalog menu; catalog --store archive (binary) or --archive-format chooses it for one CLI run.\n"
    "  CatalogExtensions (array, default [.flac,.mp3]): accepted scan extensions; TagLib supports additional formats when explicitly enabled.\n"
    "  MetadataScanMaxThreads (integer >=0, default 0): per-album metadata worker cap; 0 uses hardware concurrency (fallback 4).\n"
    "  UseFFmpegLibraryAPI (deprecated): ignored; metadata re-probes always use FFmpeg libraries.\n"
    "  ScanTier (catalog|integrity|analysis, default catalog): default metadata scan depth; catalog --profile selects standard, verify, or analyze for one run.\n"
    "  TagIssueResolution (ask|auto, default ask): FLAC-to-MP3 tag issues with several possible fixes; ask prompts in the menu before RUN and makes CLI convert stop before writing, auto applies the recommended fix.\n"
    "  ParallelJobs (integer 0-16, default 0): concurrent audio encodes during conversion; 0 uses hardware threads, at most 8; convert --jobs overrides it.\n"
    "  ContinueOnError (bool, default false): record a failed file and convert the rest instead of stopping; convert --continue-on-error/--stop-on-error override it.\n"
    "  Playlists (bool, default false): write <folder>.m3u8 listing the converted audio of each output folder; convert --playlists/--no-playlists override it.\n"
    "  SplitCueSheets (bool, default false): MP3/Opus/AAC output splits a single-file album (one audio file referenced by a .cue sheet) into tagged \"NN - Title\" tracks; convert --split-cue/--no-split-cue override it. FLAC output uses Tools.FFmpeg.Flac.Cue (split) instead, and the same flags override that.\n"
    "  LossySources (skip|copy|transcode, default skip): MP3 output of lossy sources such as AAC, MP3 or Ogg; copy keeps them unchanged, transcode re-encodes them (same-codec sources are copied); convert --lossy-sources overrides it.\n"
    "  ReplayGain (off|track|album, default off): MP3 output: ReplayGain 2.0 tags (-18 LUFS reference) measured from the decoded source; album gain covers each source folder; convert --replaygain overrides it.\n"
    "  DecodeWorkers (integer >=0, default 0): separate full-decode worker cap; 0 uses at most 4 workers.\n"
    "  MinMatchingTracksForDuplicate (integer, default 1): minimum matched tracks for a duplicate pair.\n"
    "  SizeMatchPercentageThreshold (integer, default 1): duplicate track-duration tolerance, in percent of the longer track.\n"
    "  DuplicateDurationToleranceSeconds (number, default 2): minimum duplicate duration tolerance; the larger tolerance applies.\n"
    "  DuplicateFuzzyNames (bool, default false): also match similar album names when the artists match.\n"
    "  DuplicateStripEditionText (bool, default false): ignore edition text such as (Remastered) or [Deluxe Edition] in names.\n"
    "  DuplicatePartialMatches (bool, default false): report albums whose track lists only partly match.\n"
    "  DuplicatePartialMinCoverage (integer 1-100, default 80): minimum matched percentage of the larger album for partial matches.\n"
    "  RecursionDirectorySearchDepth (integer, default 10): maximum directory depth for scans.\n"
    "  AlbumsSplitThreshold (integer, default 2000): maximum albums per metadata batch.\n"
    "  JsonBatchTargetBytes (integer, default 0): optional hard JSON byte limit; large albums split.";

void add_config_option(CLI::App* command, CommandLineOptions& options)
{
    command->add_option("--log-level", options.logLevel,
        "Detailed session-log level: info, debug, or trace. Console output stays concise.")
        ->check(CLI::IsMember({ "info", "debug", "trace" }));
    command->add_option("--config", options.configPath,
        "Read settings from this JSON file. If omitted, use the per-user config.")
        ->check([](const std::string& value) {
            return value.empty() ? "configuration path must not be empty" : std::string{};
        })
        ->each([&options](const std::string&) { options.configPathSpecified = true; });
}

std::string command_footer(const std::string& details, const std::string& examples)
{
    return details + "\n\nConfiguration:\n" + kConfigurationHelp + "\n\nExamples:\n" + examples;
}
}

int ParseCommandLine(int argc, const char* const argv[], CommandLineOptions& options)
{
    CLI::App app(
        "Catalog audio libraries, compare duplicate albums, and convert audio.");
    app.set_help_flag("-h,--help", "Show this help and exit.");
    app.set_version_flag("--version", kVersion);
    app.require_subcommand(0, 1);
    app.footer(
        "Configuration lookup: explicit --config, otherwise per-user config.\n"
        "First run creates an editable config and requires an output directory and input library; an explicitly requested invalid config is an error.\n\n"
        "Commands:\n"
        "  convert <input-dir>   Convert supported audio into a separate output tree.\n"
        "  repair <input-dir>    Inspect FLAC/MP3 and write verified repairs to a separate output tree.\n"
        "  catalog <library...>  Extract audio metadata into the shared SQLite catalog.\n"
        "  duplicates --library-id <id> [--library-id <id> ...] Find duplicate albums from the shared SQLite catalog.\n"
        "\n"
        "Run a command with --help for its inputs, outputs, applicable settings, and examples.\n\n"
        "Configuration keys:\n" + kConfigurationHelp);

    auto* convert = app.add_subcommand("convert", "Convert audio to FLAC, or lossless audio to MP3, Opus or AAC, without changing sources.");
    std::string targetFormat{ "flac" };
    auto* target = convert->add_option("--to", targetFormat, "Target: flac (default), mp3, opus (.opus) or aac (.m4a).")
        ->check(CLI::IsMember({ "flac", "mp3", "opus", "aac" }));
    auto* quality = convert->add_option("--mp3-quality", options.conversion.mp3Quality,
        "Override configured LAME VBR quality: 0 (highest) through 9 (lowest).")->check(CLI::Range(0, 9));
    auto* downmix = convert->add_flag("--downmix-to-stereo", options.conversion.downmixToStereo,
        "Downmix multichannel input to stereo for lossy targets (required for MP3 multichannel input); logs the change.");
    auto* bitrate = convert->add_option("--bitrate", options.conversion.bitrate,
        "Opus (6-510) or AAC (32-512) bitrate in kbps. Defaults to Tools.FFmpeg.Opus/Aac.BitrateKbps.")
        ->check(CLI::Range(6, 512));
    auto* preset = convert->add_option("--preset", options.conversion.preset,
        "Apply a named Conversion.Presets entry (target, quality or bitrate, ReplayGain, ...); explicit options override it.")
        ->check([](const std::string& value) {
            return value.empty() ? "preset name must not be empty" : std::string{};
        });
    convert->add_option("input-dir", options.inputPath,
        "Directory tree to convert (FLAC, APE, DSF, DFF, DSD, WV, WAV, M2TS, and M4A).")
        ->required()
        ->check([](const std::string& value) {
            return value.empty() ? "input directory must not be empty" : std::string{};
        });
    convert->add_option("--output-dir", options.outputDirectory,
        "Base output root: <root>/<normalized-flac|converted-mp3|converted-opus|converted-aac>/<input-folder-name>, preserving relative paths. Defaults to config OutDirectory.")
        ->check([](const std::string& value) {
            return isBlankPath(value) ? "output directory must not be blank" : std::string{};
        })
        ->each([&options](const std::string&) { options.outputDirectorySpecified = true; });
    auto* overwriteFlag = convert->add_flag("--overwrite", options.overwrite,
        "Replace existing destination files only after each conversion succeeds.");
    convert->add_flag("--update", options.conversion.updateExisting,
        "Incremental run using the conversion manifest, keep verified current destinations and replace changed ones.")
        ->excludes(overwriteFlag);
    convert->add_option_function<std::string>("--unverified-output", [&options](const std::string& value) {
        if (!ParseUpdateUnverifiedOutputPolicy(value, options.conversion.updateUnverifiedOutputPolicy)) {
            throw CLI::ValidationError("--unverified-output", "expected rebuild or keep");
        }
    }, "Update mode only: explicitly rebuild or keep existing destinations that have no trusted conversion manifest.")
        ->check(CLI::IsMember({ "rebuild", "keep" }));
    convert->add_option("--jobs", options.conversion.jobs,
        "Parallel audio encodes for this run: 0 automatic (up to 8) or 1-16. Defaults to ParallelJobs.")
        ->check(CLI::Range(0, 16));
    auto* convertContinue = convert->add_flag_function("--continue-on-error", [&options](std::int64_t) {
        options.conversion.continueOnError = true;
    }, "Record failed files in the audit and convert the rest (exit code 1). Defaults to ContinueOnError.");
    convert->add_flag_function("--stop-on-error", [&options](std::int64_t) {
        options.conversion.continueOnError = false;
    }, "Stop at the first failed file, overriding ContinueOnError.")->excludes("--continue-on-error");
    convert->add_option_function<std::size_t>("--max-errors", [&options](const std::size_t& value) {
        options.conversion.maxErrors = value;
    }, "With --continue-on-error: stop after this many failed files (0 = no limit); a job pauses and resumes later.")
        ->check(CLI::Range(0, 100000))->needs(convertContinue);
    convert->add_flag_function("--playlists", [&options](std::int64_t) {
        options.conversion.playlists = true;
    }, "Write <folder>.m3u8 in each output folder with converted audio. Defaults to Playlists.");
    convert->add_flag_function("--no-playlists", [&options](std::int64_t) {
        options.conversion.playlists = false;
    }, "Do not write folder playlists, overriding Playlists.")->excludes("--playlists");
    convert->add_flag_function("--split-cue", [&options](std::int64_t) {
        options.conversion.splitCueSheets = true;
    }, "Split a single-file album into tracks using its .cue sheet. Defaults to SplitCueSheets (MP3/Opus/AAC) or Tools.FFmpeg.Flac.Cue (FLAC).");
    convert->add_flag_function("--no-split-cue", [&options](std::int64_t) {
        options.conversion.splitCueSheets = false;
    }, "Do not split cue-sheet albums, overriding SplitCueSheets or Tools.FFmpeg.Flac.Cue.")->excludes("--split-cue");
    convert->add_option_function<std::string>("--lossy-sources", [&options](const std::string& value) {
        LossySourcePolicy policy{};
        ParseLossySourcePolicy(value, policy);
        options.conversion.lossySources = policy;
    }, "Lossy-target output of lossy sources: skip, copy unchanged, or transcode (same-codec sources are copied). Defaults to LossySources.")
        ->check(CLI::IsMember({ "skip", "copy", "transcode" }));
    auto* replayGain = convert->add_option_function<std::string>("--replaygain", [&options](const std::string& value) {
        ReplayGainMode mode{};
        ParseReplayGainMode(value, mode);
        options.conversion.replayGain = mode;
    }, "Lossy targets: write ReplayGain 2.0 tags (Opus: R128 gain tags) measured from the source audio (off, track, or album = per source folder). Defaults to ReplayGain.")
        ->check(CLI::IsMember({ "off", "track", "album" }));
    convert->add_option_function<int>("--max-artwork-size", [&options](int value) {
        options.conversion.maxArtworkSize = value;
    }, "MP3 output: scale embedded pictures larger than this many pixels to fit (0 keeps originals). Defaults to Tools.FFmpeg.Mp3.MaxArtworkSize.")
        ->check(CLI::Range(0, 8192));
    auto* noSidecar = convert->add_flag("--no-metadata-sidecar", options.noMetadataSidecar,
        "Do not write original-metadata sidecars; allowed only when MetadataSidecars policy for the target is optional.");
    convert->add_option_function<std::string>("--metadata-sidecar", [&options](const std::string& value) {
        MetadataSidecarFormat format{};
        ParseMetadataSidecarFormat(value, format);
        options.metadataSidecar = format;
    }, "Original-metadata sidecar for this run only: none, binary, json or both. Overrides the MetadataSidecars policy for "
        "the target, except that none is rejected when the policy is required. The configuration file is never changed.")
        ->check(CLI::IsMember({ "none", "binary", "json", "both" }))
        ->excludes(noSidecar);
    std::vector<std::string> flacAssignments;
    auto* flacSet = convert->add_option("--flac-set", flacAssignments,
        "FLAC output: override one Tools.FFmpeg.Flac setting for this run only, e.g. --flac-set Channels.Downmix=stereo; repeatable. "
        "Nested names use dots, list values (Sources.ExtraFormats) are comma separated. The configuration file is never changed.")
        ->type_name("KEY=VALUE")->expected(1)->allow_extra_args(false)
        ->multi_option_policy(CLI::MultiOptionPolicy::TakeAll);
    add_config_option(convert, options);
    convert->footer(command_footer(
        "FLAC output: by default supported inputs become 16-bit/44.1 kHz FLAC with triangular dithering and mapped tags/pictures; Tools.FFmpeg.Flac (or --flac-set for one run) selects the sample-rate, bit-depth and channel policies, encoder settings and the other FLAC options. Every other regular file in a written folder, including unsupported audio, is copied unchanged, as are folders without audio. A folder subtree containing audio but nothing to convert is skipped and listed in conversion-audit.json; a library without conversions writes only that report. Directory links and unsupported filesystem entries fail instead of being silently omitted. Native FLAC inputs also retain original metadata in .flac.flac-metadata (binary) or .flac.flac-metadata.json sidecars, per MetadataSidecars; source technical fields do not describe the converted audio. MP3 output: FLAC and other lossless inputs (PCM, ALAC, APE, WavPack, TTA, DSD); lossy inputs follow --lossy-sources/LossySources (skip by default). libmp3lame VBR quality 0 by default, ID3v2.4 tags/artwork, an original FLAC metadata sidecar for FLAC inputs (per MetadataSidecars) and unchanged non-audio companion files. MP3 retains 44.1/48 kHz; other accepted rates become 48 kHz. Multichannel MP3 requires --downmix-to-stereo. Converted audio requires verified source depth >=16 and rate >=44100 Hz. Paths are preserved under a separate output directory; sources are never replaced. Existing destinations fail unless --overwrite (replace all) or --update (trust the completed manifest, keep verified current outputs and rebuild stale ones) is supplied. For unverified existing outputs, --update requires --unverified-output rebuild|keep; orphan outputs are reported and never deleted. By default the run stops at the first failed file and keeps completed outputs; --continue-on-error records failures in conversion-audit.json and converts the rest. Audio files are encoded in parallel (--jobs, ParallelJobs). --playlists writes a UTF-8 <folder>.m3u8 of the converted tracks in each output folder. --replaygain track|album writes ReplayGain 2.0 tags to converted MP3s; --update does not retag up-to-date files (use --overwrite).",
        "  AudioLibraryToolkit convert \"D:\\Music\" --output-dir \"E:\\Converted\"\n"
        "  AudioLibraryToolkit convert \"D:\\Music\" --output-dir \"E:\\Converted\" --update --jobs 4 --continue-on-error\n"
        "  AudioLibraryToolkit convert \"D:\\Music\" --preset portable-mp3 --output-dir \"E:\\Converted\"\n"
        "  AudioLibraryToolkit convert \"D:\\Music\" --config \"D:\\settings\\config.json\""));
    convert->callback([&options, &targetFormat, &flacAssignments, target, preset, quality, downmix, replayGain, bitrate, flacSet] {
        ParseAudioTarget(targetFormat, options.conversion.target);
        options.conversion.targetSpecified = target->count() > 0;
        options.action = CommandAction::Convert;
        if (options.conversion.updateUnverifiedOutputPolicy != UpdateUnverifiedOutputPolicy::Unspecified &&
            !options.conversion.updateExisting) {
            throw CLI::ValidationError("--unverified-output requires --update");
        }
        if (flacSet->count()) {
            if (options.conversion.target != AudioTarget::Flac) {
                throw CLI::ValidationError("--flac-set requires FLAC output (omit --to or use --to flac)");
            }
            options.conversion.flacOverrides = flacOverridesFromAssignments(flacAssignments);
        }
        if (!target->count() && (quality->count() || downmix->count() || bitrate->count() || replayGain->count())) {
            if (!preset->count()) {
                throw CLI::ValidationError(
                    "--mp3-quality, --downmix-to-stereo, --bitrate and --replaygain require --to or --preset");
            }
            return; // Validated against the preset's target once the configuration is loaded.
        }
        const auto selected = options.conversion.target;
        if (quality->count() && selected != AudioTarget::Mp3) {
            throw CLI::ValidationError("--mp3-quality requires --to mp3");
        }
        if ((downmix->count() || replayGain->count()) && !IsLossyTarget(selected)) {
            throw CLI::ValidationError("--downmix-to-stereo and --replaygain require --to mp3, opus or aac");
        }
        if (bitrate->count()) {
            if (selected != AudioTarget::Opus && selected != AudioTarget::Aac) {
                throw CLI::ValidationError("--bitrate requires --to opus or --to aac");
            }
            if ((selected == AudioTarget::Opus && options.conversion.bitrate > 510) ||
                (selected == AudioTarget::Aac && options.conversion.bitrate < 32)) {
                throw CLI::ValidationError("--bitrate is outside the target range (Opus 6-510, AAC 32-512 kbps)");
            }
        }
    });

    auto* repair = app.add_subcommand("repair",
        "Inspect FLAC/MP3 metadata, stream integrity, container or strict decode; metadata-only repair by default.");
    repair->add_option("input-dir", options.inputPath, "Audio library directory to inspect.")
        ->required()
        ->check([](const std::string& value) {
            return value.empty() ? "input directory must not be empty" : std::string{};
        });
    repair->add_option("--output-dir", options.outputDirectory,
        "Base output root. Repaired folders are written under <root>/repaired-metadata/<library-name>; defaults to OutDirectory.")
        ->check([](const std::string& value) {
            return isBlankPath(value) ? "output directory must not be blank" : std::string{};
        })
        ->each([&options](const std::string&) { options.outputDirectorySpecified = true; });
    repair->add_flag("--overwrite", options.overwrite,
        "Replace existing repair destinations only after each output is verified.");
    repair->add_flag("--dry-run", options.repairDryRun,
        "Inspect and print a complete JSON report without writing repair output.");
    repair->add_flag("--remove-id3v1", options.repairRemoveId3v1,
        "Allow removal of redundant MP3 ID3v1 tags (kept by default for older players).");
    repair->add_option("--jobs", options.repairJobs, "Maximum parallel repair workers (1-16; default 4).")
        ->check(CLI::Range(1, 16));
    for (std::size_t i = 0; i < RepairCategoryOptions::Fields.size(); ++i) {
        const auto& field = RepairCategoryOptions::Fields[i];
        const std::string flag = std::string("--") + field.key + "-mode";
        repair->add_option_function<std::string>(flag, [&options, i, flag](const std::string& value) {
            const auto& field = RepairCategoryOptions::Fields[i];
            RepairIntegrity::Mode mode;
            if (!field.Parse(value, mode)) throw CLI::ValidationError(flag, field.Choices());
            options.repairCategories.modes[i] = mode;
        }, "Override RepairCategories." + std::string(field.key) + " for this run: " + field.Choices() + ".");
    }
    repair->add_flag("--recover-flac", options.recoverFlac,
        "Opt in to additional FLAC header and metadata recovery with original PCM authentication; requires integrity detect or fix.");
    std::string ruleHelp = "Comma-separated filter within enabled categories; never enables a category. Rules:";
    for (const auto& rule : RepairRules::Catalog()) {
        ruleHelp += "\n    " + rule.id + (rule.canFix ? " [fix]: " : " [report]: ") + rule.description;
    }
    repair->add_option("--rules", options.repairRules, ruleHelp)
        ->delimiter(',')
        ->check([](const std::string& value) {
            return RepairRules::IsKnownRule(value) ? std::string{} : "unknown repair rule: " + value;
        });
    repair->add_option("--catalog-library-id", options.repairCatalogLibraryId,
        "Use committed findings from this SQLite library to select repair candidates; requires --catalog-finding.")
        ->check([](const std::string& value) {
            return isBlankPath(value) ? "catalog library ID must not be blank" : std::string{};
        });
    repair->add_option("--catalog-finding", options.repairCatalogFindingCodes,
        "Catalog finding code to select (repeatable; exact code, for example MISSING_TITLE).")
        ->expected(1, -1)
        ->check([](const std::string& value) {
            return value.empty() ? "catalog finding code must not be empty" : std::string{};
        });
    add_config_option(repair, options);
    repair->footer(command_footer(
        "Detect reports findings without making edits. Metadata fixes preserve the copied audio byte range. Integrity fixes may change file bytes but never decoded audio; they require strict PCM proof even with --decode-mode off. MP3 edge rules remove only unframed leading/trailing bytes; a leading Xing/Info/VBRI carrier remains for review. Container and full-decode checks never make edits. Redundant MP3 ID3v1 tags are kept by default; --remove-id3v1 requires metadata fix mode. --dry-run prints a complete JSON report without writing repair output. --catalog-library-id plus one or more --catalog-finding limits inspection to current files carrying those committed catalog findings; the report labels the partial scope, and findings are freshly analyzed before any repair. Only affected folders are copied; sources are never modified. Findings needing review exit with code 1. Existing destinations fail unless --overwrite is supplied.",
        "  AudioLibraryToolkit repair \"D:\\Music\"\n"
        "  AudioLibraryToolkit repair \"D:\\Music\" --output-dir \"E:\\Repaired\"\n"
        "  AudioLibraryToolkit repair \"D:\\Music\" --rules flac.duplicate-comments,mp3.redundant-id3v1\n"
        "  AudioLibraryToolkit repair \"D:\\Music\" --integrity-mode fix --rules flac.trailing-data --dry-run\n"
        "  AudioLibraryToolkit repair \"D:\\Music\" --integrity-mode fix --rules mp3.leading-data,mp3.trailing-data\n"
        "  AudioLibraryToolkit repair \"D:\\Music\" --output-dir \"E:\\Repaired\" --integrity-mode fix --recover-flac"));
    repair->callback([&options] {
        options.action = CommandAction::Repair;
        if (options.repairCatalogLibraryId.empty() != options.repairCatalogFindingCodes.empty()) {
            throw CLI::ValidationError("repair",
                "--catalog-library-id and at least one --catalog-finding must be supplied together.");
        }
        // Old CLI scripts consume progress as well as a schema-2 JSON line. Workers never opt in.
        options.legacyRepairProgress = options.repairDryRun &&
            std::ranges::none_of(options.repairCategories.modes, [](const auto& mode) { return mode.has_value(); });
    });

    auto* catalog = app.add_subcommand("catalog", "Catalog audio libraries in shared SQLite.");
    catalog->add_option("libraries", options.catalogLibraries, "Configured library IDs or source directories.")
        ->required()->expected(1, -1);
    catalog->add_option("--output-dir", options.outputDirectory, "Base directory for run reports and optional exports.")
        ->check([](const std::string& value) {
            return isBlankPath(value) ? "output directory must not be blank" : std::string{};
        })
        ->each([&options](const std::string&) { options.outputDirectorySpecified = true; });
    catalog->add_option("--profile", options.scanTier, "Extraction profile: standard, verify, or analyze.")
        ->check(CLI::IsMember({ "standard", "verify", "analyze" }))
        ->each([&options](const std::string&) { options.scanTierSpecified = true; });
    const auto optionalGroupNames = CLI::IsMember({ "raw-tags", "findings", "integrity", "signal" });
    catalog->add_option("--include-group", options.catalogGroupsToInclude,
        "Include an optional extraction group (repeatable): raw-tags, findings, integrity, signal.")
        ->check(optionalGroupNames);
    catalog->add_option("--exclude-group", options.catalogGroupsToExclude,
        "Exclude an optional extraction group (repeatable): raw-tags, findings, integrity, signal.")
        ->check(optionalGroupNames);
    catalog->add_option("--store", "Optional export sinks: json, archive, or json,archive.")
        ->check(CLI::IsMember({ "json", "archive", "json,archive", "archive,json" }))
        ->expected(1)
        ->each([&options](const std::string& value) {
            options.exportCatalogJson = options.exportCatalogJson || value.find("json") != std::string::npos;
            if (value.find("archive") != std::string::npos && !options.flacMetadataArchiveSpecified &&
                options.flacMetadataArchive == MetadataSidecarFormat::None) {
                options.flacMetadataArchive = MetadataSidecarFormat::Binary;
            }
        });
    catalog->add_option_function<std::string>("--archive-format", [&options](const std::string& value) {
            ParseMetadataSidecarFormat(value, options.flacMetadataArchive);
            options.flacMetadataArchiveSpecified = true;
        }, "Original FLAC metadata archive for this run: none, binary, json, or both (overrides --store archive).")
        ->check(CLI::IsMember({ "none", "binary", "json", "both" }));
    catalog->add_flag("--full-rescan,--deep", options.fullRescan,
        "Deep rescan: re-read every file instead of reusing unchanged committed records (default: quick rescan).");
    catalog->add_flag("--allow-mass-removal", options.allowMassRemoval, "Authorize catalog reconciliation above the safety threshold.");
    auto* catalogContinue = catalog->add_flag("--continue-on-error", options.catalogContinueOnError,
        "Publish the readable tracks and record unreadable ones for review and retry (exit code 1). "
        "By default any unreadable track leaves the previous catalog unchanged.");
    catalog->add_option_function<std::size_t>("--max-errors", [&options](const std::size_t& value) {
        options.maxErrors = value;
    }, "With --continue-on-error: stop after this many unreadable tracks (0 = no limit); a job pauses and resumes later.")
        ->check(CLI::Range(0, 100000))->needs(catalogContinue);
    add_config_option(catalog, options);
    catalog->callback([&options] {
        options.action = CommandAction::Catalog;
        if (options.scanTierSpecified) {
            options.scanTier = options.scanTier == "verify" ? "integrity" :
                options.scanTier == "analyze" ? "analysis" : "catalog";
        }
        const auto groupKey = [](const std::string& name) -> std::string {
            return name == "raw-tags" ? "rawTags" : name;
        };
        const auto applyGroups = [&](const std::vector<std::string>& groups, bool enabled) {
            for (const auto& name : groups) {
                const auto key = groupKey(name);
                if (!options.catalogGroupOverrides.emplace(key, enabled).second) {
                    throw CLI::ValidationError("catalog",
                        "A catalog extraction group cannot be selected more than once or both included and excluded.");
                }
            }
        };
        applyGroups(options.catalogGroupsToInclude, true);
        applyGroups(options.catalogGroupsToExclude, false);
        CatalogExtractionSelection selection;
        std::string error;
        if (!CatalogExtractionSelection::FromProfile(options.scanTier,
                options.catalogGroupOverrides, selection, error)) {
            throw CLI::ValidationError("catalog", error);
        }
    });

    auto* catalogs = app.add_subcommand("catalogs", "List library IDs and their committed SQLite catalog state.");
    add_config_option(catalogs, options);
    catalogs->callback([&options] {
        options.action = CommandAction::ListCatalogs;
    });

    auto* catalogExport = app.add_subcommand("catalog-export", "Export committed catalog records as UTF-8 CSV.");
    catalogExport->add_option("--library-id", options.exportLibraryIds,
        "Select a committed library ID; repeat to select multiple libraries.")
        ->required()->expected(1, -1);
    catalogExport->add_option("--format", options.catalogExportFormat,
        "Export as csv or json.")
        ->check([](const std::string& value) {
            return value == "csv" || value == "json"
                ? std::string{} : "format must be csv or json";
        });
    std::vector<std::string> requestedExportFields;
    catalogExport->add_option("--include", requestedExportFields,
        "Data groups to include (repeatable); identity is always included.")
        ->expected(1, -1);
    catalogExport->add_option("--audio-format", options.catalogExportAudioFormat,
        "Include only tracks whose cataloged format matches this value (default: all).")
        ->check([](const std::string& value) {
            return isBlankPath(value) ? "audio format must not be blank" : std::string{};
        });
    catalogExport->add_option("--finding-code", options.catalogExportFindingCodes,
        "Include only tracks with this exact finding code (repeatable; codes are ORed).")
        ->check([](const std::string& value) {
            return isBlankPath(value) ? "finding code must not be empty" : std::string{};
        })
        ->expected(1, -1);
    catalogExport->add_flag("--preview", options.preview,
        "Show matching counts and sample records without writing files.");
    catalogExport->add_option("--output-dir", options.outputDirectory,
        "Base directory for the new catalog-export folder.")
        ->check([](const std::string& value) {
            return isBlankPath(value) ? "output directory must not be blank" : std::string{};
        })
        ->each([&options](const std::string&) { options.outputDirectorySpecified = true; });
    add_config_option(catalogExport, options);
    catalogExport->callback([&options, &requestedExportFields] {
        options.action = CommandAction::ExportCatalogCsv;
        if (!requestedExportFields.empty()) {
            static const std::set<std::string> validFields{
                "technical", "normalizedTags", "rawTags", "structure", "findings", "verification"
            };
            options.catalogExportFields.clear();
            for (const auto& field : requestedExportFields) {
                if (!validFields.contains(field)) {
                    throw CLI::ValidationError("catalog-export",
                        "--include must be technical, normalizedTags, rawTags, structure, findings or verification");
                }
                if (!options.catalogExportFields.insert(field).second) {
                    throw CLI::ValidationError("catalog-export", "--include field was selected more than once");
                }
            }
        }
        std::set<std::string> uniqueFindingCodes;
        for (const auto& code : options.catalogExportFindingCodes) {
            if (!uniqueFindingCodes.insert(code).second) {
                throw CLI::ValidationError("catalog-export", "--finding-code was selected more than once");
            }
        }
    });
    catalogExport->footer(command_footer(
        "Exports selected committed SQLite records without reading source audio. CSV writes selected tables; JSON writes catalog.json. Use --include to choose technical, normalizedTags, rawTags, structure, findings and verification data. --audio-format and --finding-code filter matching tracks. --preview shows the matching count and sample records without writing. Existing export files are never overwritten.",
        "  AudioLibraryToolkit catalog-export --library-id <id>\n"
        "  AudioLibraryToolkit catalog-export --library-id <id> --format json --include technical --include findings --finding-code MISSING_TITLE --preview\n"
        "  AudioLibraryToolkit catalog-export --library-id <id> --library-id <other-id> --output-dir \"E:\\Reports\""));

    auto* duplicates = app.add_subcommand("duplicates", "Find duplicate albums in a committed catalog.");
    auto* duplicateIds = duplicates->add_option("--library-id", options.duplicateLibraryIds,
        "Select a committed catalog library ID; repeat to select multiple libraries.")
        ->expected(1, -1);
    duplicates->add_flag("--open", options.openDuplicateFolders,
        "Open matching album folders in the operating system's file manager; by default only report matches.");
    duplicates->add_option("--report", options.reportPath,
        "Write a JSON report of duplicate groups to this new file (refuses to overwrite).");
    add_config_option(duplicates, options);
    duplicates->footer(command_footer(
        "Use catalogs to list library IDs. Duplicate groups are printed without prompting. Use --open to launch matching folders in the operating system's file manager and --report to save a JSON report.",
        "  AudioLibraryToolkit duplicates --library-id <id> --library-id <other-id>\n"
        "  AudioLibraryToolkit duplicates --library-id <id> --open\n"
        "  AudioLibraryToolkit duplicates --library-id <id> --report \"E:\\Reports\\duplicates.json\""));
    duplicates->callback([&options] {
        if (options.duplicateLibraryIds.empty()) {
            throw CLI::ValidationError("duplicates", "Select at least one committed catalog library ID.");
        }
        options.action = CommandAction::Duplicates;
    });

    auto* trackDuplicates = app.add_subcommand("track-duplicates",
        "Report exact duplicate tracks found in committed catalog hashes.");
    trackDuplicates->add_option("--library-id", options.trackDuplicateLibraryIds,
        "Select a committed catalog library ID; repeat to select multiple libraries.")
        ->required()->expected(1, -1);
    trackDuplicates->add_option("--report", options.reportPath,
        "Write the track-level JSON report to this new file (refuses to overwrite).")
        ->required();
    add_config_option(trackDuplicates, options);
    trackDuplicates->footer(command_footer(
        "Uses only whole-file SHA-256 and verified decoded-PCM SHA-256 values already present in the committed catalog. Missing hashes are reported as insufficient evidence; audio is never decoded on demand.",
        "  AudioLibraryToolkit track-duplicates --library-id <id> --report \"E:\\Reports\\tracks.json\""));
    trackDuplicates->callback([&options] {
        options.action = CommandAction::TrackDuplicates;
    });

    auto* resume = app.add_subcommand("resume",
        "Resume a paused or interrupted convert, catalog or repair job from where it stopped.");
    resume->add_option("job-id", options.jobId, "Job id shown by 'jobs list' or the startup notice.")->required();
    resume->add_option("--jobs", options.resumeJobs, "Override parallel workers for this session (convert 0-16, repair 1-16).")
        ->check(CLI::Range(0, 16));
    resume->add_flag("--skip-suspect", options.skipSuspect,
        "Leave out items that were in progress during two consecutive interruptions (possible crash causes).");
    resume->add_flag("--accept-changes", options.acceptJobChanges,
        "Resume even though the configuration that shapes the output changed since the job started.");
    resume->add_flag("--allow-mass-removal", options.allowMassRemoval,
        "Catalog jobs only: authorize reconciliation above the safety threshold for this session.");
    resume->footer(command_footer(
        "Completed items are verified against the job journal and kept; the item that was in progress when the job stopped is redone. Sources are never modified. Exit code 3 means the job paused again; 1 means it needs review or failed.",
        "  AudioLibraryToolkit jobs list\n"
        "  AudioLibraryToolkit resume convert-20250101-120000-1a2b"));
    resume->callback([&options] { options.action = CommandAction::Resume; });

    auto* jobs = app.add_subcommand("jobs", "List, dismiss or retry paused, interrupted and failed jobs.");
    jobs->require_subcommand(1, 1);
    auto* jobsList = jobs->add_subcommand("list", "List unfinished jobs.");
    jobsList->add_flag("--all", options.jobsAll, "Include jobs whose output no longer carries an in-progress marker.");
    jobsList->add_flag("--json", options.jobsJson, "Print one JSON record per line.");
    jobsList->callback([&options] { options.action = CommandAction::Jobs; options.jobsCommand = "list"; });
    auto* jobsDismiss = jobs->add_subcommand("dismiss",
        "Forget a job's resume state. Its partial output and in-progress marker are left untouched.");
    jobsDismiss->add_option("job-id", options.jobId, "Job id.")->required();
    jobsDismiss->callback([&options] { options.action = CommandAction::Jobs; options.jobsCommand = "dismiss"; });
    auto* jobsRetry = jobs->add_subcommand("retry",
        "Rerun only the failed items of a job that finished with failed items (update mode keeps finished outputs).");
    jobsRetry->add_option("job-id", options.jobId, "Job id.")->required();
    jobsRetry->callback([&options] { options.action = CommandAction::Jobs; options.jobsCommand = "retry"; });
    jobs->footer(command_footer(
        "Job state is kept per user, outside the source and output folders. Pause a running convert or repair with Ctrl+C: the first press finishes the current album, the second the current item, the third stops immediately (still resumable).",
        "  AudioLibraryToolkit jobs list\n"
        "  AudioLibraryToolkit jobs dismiss convert-20250101-120000-1a2b\n"
        "  AudioLibraryToolkit jobs retry convert-20250101-120000-1a2b"));

    try
    {
        app.parse(argc, argv);
    }
    catch (const CLI::ParseError& error)
    {
        const int result = app.exit(error, std::cout, std::cerr);
        if (result != 0) RunLogging::RecordError(std::string("Command line: ") + error.what());
        return result == 0 ? 0 : 2;
    }

    if (options.action == CommandAction::None)
    {
        std::cout << app.help();
        return 0;
    }

    return 1;
}
