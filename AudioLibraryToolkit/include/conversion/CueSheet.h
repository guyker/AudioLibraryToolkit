#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// A track of a single-file album image cut by its cue sheet (seconds from the image start).
struct CueSegment
{
    double start{ 0 };
    std::optional<double> end{}; // Empty for the last track: decode to the end of the image.
    std::filesystem::path cueSheet;
    // Track tags written over the image's tags (TITLE, ARTIST, ALBUM, TRACKNUMBER, ...).
    std::vector<std::pair<std::string, std::string>> tags;
};

struct CueTrack
{
    int number{ 0 };
    double start{ 0 }; // INDEX 01, seconds
    std::string title;
    std::string performer;
};

struct CueSheet
{
    std::string file; // the single FILE entry
    std::string title;
    std::string performer;
    std::string date;
    std::string genre;
    std::string discNumber;
    std::vector<CueTrack> tracks;
};

namespace CueSheetParser
{
// Parses cue text (UTF-8 with optional BOM, otherwise Latin-1). Splittable sheets have exactly one FILE,
// at least two AUDIO tracks, and strictly increasing INDEX 01 times; error explains any other sheet.
bool ParseText(std::string text, CueSheet& sheet, std::string& error);
bool Parse(const std::filesystem::path& cue, CueSheet& sheet, std::string& error);
// The sheet's text as UTF-8 without a BOM (Latin-1 sheets are converted); at most 1 MiB.
bool ReadText(const std::filesystem::path& cue, std::string& text, std::string& error);
// The candidate the FILE entry names: an exact case-insensitive file name, otherwise a unique stem match
// (cue sheets often keep the name of the original WAV after the image was compressed).
std::optional<std::filesystem::path> ResolveAudio(const CueSheet& sheet,
    const std::vector<std::filesystem::path>& candidates);
// Segments in track order with tags; track names use TrackFileStem.
std::vector<CueSegment> Segments(const CueSheet& sheet, const std::filesystem::path& cue);
// "NN - Title" with characters invalid in file names removed ("NN - Track NN" without a title).
std::string TrackFileStem(const CueSheet& sheet, std::size_t index);
}
