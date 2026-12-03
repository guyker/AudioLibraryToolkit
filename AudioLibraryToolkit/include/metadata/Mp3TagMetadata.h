#pragma once

#include <filesystem>
#include <map>
#include <string>
#include <vector>

#include "Mp3TagIssues.h"

namespace Mp3TagMetadata
{
using TagMap = std::map<std::string, std::vector<std::string>>;

// Writes the source's tags as ID3v2.4: native FLAC comments after the selected tag-issue resolutions,
// otherwise TagLib's unified properties. A source TagLib cannot read keeps FFmpeg's mapped tags.
// Computed REPLAYGAIN_* key/value pairs; when supplied they replace all source gain tags.
using ReplayGainTags = std::vector<std::pair<std::string, std::string>>;
bool WriteFromSource(const std::filesystem::path& source,
    const std::filesystem::path& temporaryMp3, const Mp3TagIssues::Resolutions& resolutions,
    std::string& error, const ReplayGainTags* replayGain = nullptr);
// Replaces these tags in an encoded output (pictures kept) and drops whole-image cue and track-count tags.
using OverrideTags = std::vector<std::pair<std::string, std::string>>;
// dropSourceTrackGain removes track gain/peak copied from the whole source image (no computed ReplayGain).
bool ApplyOverrides(const std::filesystem::path& temporaryOutput, const OverrideTags& overrides, std::string& error,
    bool dropSourceTrackGain = false);
// TagLib's unified properties of any supported source; readable is false when TagLib cannot open it.
bool ReadSourceProperties(const std::filesystem::path& source, TagMap& tags, bool& readable,
    std::string& error);
bool Read(const std::filesystem::path& mp3, TagMap& tags, std::string& error);
}
