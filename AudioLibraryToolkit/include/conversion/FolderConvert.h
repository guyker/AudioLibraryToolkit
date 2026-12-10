#pragma once

#include <array>
#include <string>
#include <string_view>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <vector>
#include "ConversionOptions.h"
#include "CueSheet.h"

namespace fs = std::filesystem;
namespace RunLogging { class PhaseProgress; }

struct ScanInfo {
    long folders_count;

    long not_convertable_file_count;
    long not_regular_file_count;
    long file_with_no_extension_count;
    long convertable_file_count;

    long long convertable_files_size;

    std::vector<fs::directory_entry> mediaList;
};

struct PlannedFileConversion {
    fs::path source;
    fs::path target;
    fs::path temporary;
    // Update mode: an outdated destination (or stale sidecar) is replaced for this file only.
    bool replace{ false };
    // A track cut from a single-file album image by its cue sheet (SplitCueSheets).
    std::optional<CueSegment> segment{};
    // FLAC output: the album cue sheet embedded as the CUESHEET tag of this whole-image file.
    fs::path embeddedCue{};
    fs::path associatedSource{};
    std::optional<ConversionFileSnapshot> sourceSnapshot{};
    std::optional<ConversionFileSnapshot> associatedSourceSnapshot{};
};

struct ConversionAuditFile {
    PlannedFileConversion file;
    std::string kind;
    std::string status;
    std::optional<ConversionFileSnapshot> sourceSnapshot{};
    std::optional<ConversionFileSnapshot> outputSnapshot{};
};

// A generated per-folder playlist; file.source is the album source folder.
struct PlannedPlaylist {
    PlannedFileConversion file;
    // Audio destinations in playlist order (planned and up-to-date); failed ones are omitted when written.
    std::vector<PlannedFileConversion> tracks;
};

// A source subtree omitted from FLAC output because it contains audio but nothing to convert.
struct SkippedDirectory {
    fs::path source;
    std::size_t files{ 0 };
    std::size_t audioFiles{ 0 };
};

// An MP3 source whose FLAC metadata has tag issues needing a resolution choice.
struct TagIssueFile {
    fs::path source;
    Mp3TagIssues::Found found;
};

struct FolderConversionPlan {
    fs::path input;
    fs::path output;
    bool overwrite{ false };
    // Resolved run policies.
    bool update{ false };
    bool continueOnError{ false };
    std::size_t maxErrors{ 0 }; // 0: no limit; only meaningful with continueOnError.
    std::size_t workers{ 1 };
    bool playlists{ false };
    bool splitCueSheets{ false };
    // Images split into tracks, with their cue sheets.
    std::vector<std::pair<fs::path, fs::path>> splitImages;
    // FLAC output: album images that carry their cue sheet as a CUESHEET tag (the .cue file is still copied).
    bool embedCueSheets{ false };
    std::vector<std::pair<fs::path, fs::path>> embeddedCueImages;
    LossySourcePolicy lossySources{ LossySourcePolicy::Skip };
    ReplayGainMode replayGain{ ReplayGainMode::Off };
    ConversionOptions options;
    std::string profileFingerprint;
    std::vector<PlannedFileConversion> audio;
    std::vector<PlannedFileConversion> companions;
    std::vector<ConversionAuditFile> auditOnlyFiles;
    std::vector<ConversionAuditFile> retainedManifestFiles;
    std::vector<PlannedPlaylist> playlistFiles;
    std::vector<fs::path> upToDatePlaylists;
    std::vector<fs::path> directories;
    std::vector<SkippedDirectory> skippedDirectories;
    std::vector<fs::path> skippedAudio;
    // Lossy-target runs: lossy sources copied unchanged (LossySourcePolicy::Copy, or same-codec Transcode).
    std::vector<fs::path> lossyCopies;
    // Update mode: sources whose destinations are already up to date and are not rewritten.
    std::vector<fs::path> upToDateAudio;
    std::vector<fs::path> upToDateCompanions;
    std::vector<fs::path> unverifiedOutputs;
    std::vector<fs::path> profileMismatches;
    std::vector<fs::path> orphanOutputs;
    std::vector<fs::path> existingTargets;
    std::vector<fs::path> collisions;
    std::vector<TagIssueFile> tagIssueFiles;
    std::vector<fs::path> tagIssueSkipped;
    // Resume with skipSuspects: audio sources left out because earlier sessions died while converting them.
    std::vector<fs::path> skippedSuspects;
    // Resume: destinations confirmed by the job journal (also counted in the up-to-date lists).
    std::size_t resumedInstalled{ 0 };
};

struct ConversionProgress {
    std::size_t converted{ 0 };
    std::size_t copied{ 0 };
    std::size_t upToDate{ 0 };
    std::size_t failed{ 0 };
    fs::path actualOutput;
};

class FolderConvert
{
public:
    // ExecuteConversion / ConvertAudioFolderToOutput result when the run paused (F-014): the output keeps
    // its in-progress marker and the job can be resumed. 0 = completed, 1 = completed with errors, -1 = failed.
    static constexpr int PausedResult = 2;

    static int ScanAudioFiles(ScanInfo& scanInfo, const std::filesystem::path& directory, bool bAsync = false);
    static int ConvertAudioFolderToOutput(
        const std::filesystem::path& inputDirectory,
        const std::filesystem::path& outputDirectory,
        bool overwrite,
        ConversionOptions options = {},
        bool autoResolveTagIssues = false);
    static int PrepareConversion(
        const fs::path& input, const fs::path& output, bool overwrite,
        ConversionOptions options, FolderConversionPlan& plan);
    // Number of planned files affected by each tag-issue kind.
    static std::array<std::size_t, Mp3TagIssues::KindCount> CountTagIssues(const FolderConversionPlan& plan);
    // Stores the resolutions in the plan and removes files (and companions of folders left without audio)
    // affected by a kind resolved as SkipFiles. Stop must be handled by the caller before this call.
    static void ApplyTagIssueResolutions(FolderConversionPlan& plan, const Mp3TagIssues::Resolutions& resolutions);
    // Reports blocked plans with console summaries and file-only paths; returns whether execution is blocked.
    static bool ReportDestinationConflicts(const FolderConversionPlan& plan);
    // Optional counters accumulate across plans, only after successful installation.
    static int ExecuteConversion(const FolderConversionPlan& plan, ConversionProgress* progress = nullptr,
        RunLogging::PhaseProgress* overallProgress = nullptr);
    
    static int ConverAudioFolder(const std::filesystem::path& directory, const ScanInfo scanInfo, bool bAsync);
    //static int ConverAudioFolder(const std::filesystem::path& directory, const ScanInfo scanInfo, bool bAsync = false);
    static int ConverAudioFolder2(const std::filesystem::path& directory, const ScanInfo scanInfo, bool bAsync = false);

private:

    static constexpr std::string_view GetTargetFileType() {
        return ".flac";
    }   
};
