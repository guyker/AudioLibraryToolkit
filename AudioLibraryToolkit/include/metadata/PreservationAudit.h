#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "Mp3TagIssues.h"

namespace PreservationAudit
{
bool VerifyCopy(const std::filesystem::path& source, const std::filesystem::path& copy);
// Reads native FLAC comments and counts FLAC-only blocks; false with error when unreadable.
bool ReadFlacTagSource(const std::filesystem::path& flac, Mp3TagIssues::FlacTagSource& source,
    std::string& error);
// True when the file starts with the native FLAC marker (after an optional ID3 prefix).
bool IsNativeFlac(const std::filesystem::path& path);
enum class Status
{
    Preserved,
    Normalized,
    SidecarOnly,
    MissingOrChanged,
    NotVerified,
    SourceOnly
};

struct Entry
{
    Status status;
    std::string resource;
    std::string name;
    std::string detail;
    bool fatal{ false };
};

struct Result
{
    std::vector<Entry> entries;
    bool ok{ true };
};

// verifiedArchive must mean FlacMetadata::Verify succeeded for the archive that will be installed.
// Differences caused by the selected tag-issue resolutions are reported as non-fatal.
// recomputedReplayGain means ReplayGain/R128 tags were deliberately replaced or stripped, so a changed
// or absent gain tag is reported as Normalized instead of lost.
// allowances name deliberate changes the run was asked to make: dropping every picture but the front cover,
// and writing or replacing the CUESHEET field with the album's cue sheet. They are reported as Normalized.
struct Allowances
{
    bool droppedNonFrontPictures{ false };
    bool embeddedCueSheet{ false };
    // The channel count or layout was deliberately changed, so the layout mask tag may be dropped or rewritten.
    bool channelLayoutChanged{ false };
    // Reference encodes keyed by source stream index, never hashes taken from the converted file.
    std::map<int, std::string> resizedPictureHashes;
    bool picturesOnly{ false };
};
Result Compare(const std::filesystem::path& source,
    const std::filesystem::path& temporaryOutput, bool verifiedArchive,
    const Mp3TagIssues::Resolutions& resolutions = {}, int maxArtworkSize = 0,
    bool recomputedReplayGain = false, const Allowances& allowances = {});
const char* StatusName(Status status);
}
