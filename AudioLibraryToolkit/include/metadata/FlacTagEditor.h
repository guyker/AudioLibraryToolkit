#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// In-place tag edits of a finished FLAC output (the temporary file, before verification and installation).
// Only the Vorbis comment block is rewritten; the audio frames, STREAMINFO and pictures are kept.
namespace FlacTagEditor
{
struct Edits
{
    // Renames alias keys (TRACK, DISC, ALBUM ARTIST, YEAR...) to the standard names. TagLib stores keys in upper case.
    bool normalizeKeys{ false };
    // Replaces every REPLAYGAIN_* and R128_* field with `replayGain`; an empty list removes them.
    bool replaceReplayGain{ false };
    std::vector<std::pair<std::string, std::string>> replayGain{};
    bool removeEncoder{ false };
    // Stores this text in the CUESHEET field, replacing an existing one.
    std::optional<std::string> cueSheet{};

    bool Any() const
    {
        return normalizeKeys || replaceReplayGain || removeEncoder || cueSheet.has_value();
    }
};

// `warnings` receives conflicts that were left as they are, for the log. Returns false with `error` on failure.
bool Apply(const std::filesystem::path& flac, const Edits& edits, std::vector<std::string>& warnings,
    std::string& error);
}
