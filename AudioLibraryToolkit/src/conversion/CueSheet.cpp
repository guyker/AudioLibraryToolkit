#include "CueSheet.h"

#include <charconv>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string_view>

#include "CommonUtils.h"

namespace
{
bool isValidUtf8(const std::string& text)
{
    std::size_t index = 0;
    while (index < text.size()) {
        const auto lead = static_cast<unsigned char>(text[index]);
        std::size_t length = lead < 0x80 ? 1 : (lead >> 5) == 0x6 ? 2 : (lead >> 4) == 0xE ? 3 : (lead >> 3) == 0x1E ? 4 : 0;
        if (length == 0 || index + length > text.size()) return false;
        for (std::size_t next = 1; next < length; ++next) {
            if ((static_cast<unsigned char>(text[index + next]) & 0xC0) != 0x80) return false;
        }
        index += length;
    }
    return true;
}

std::string latin1ToUtf8(const std::string& text)
{
    std::string result;
    result.reserve(text.size() * 2);
    for (const char character : text) {
        const auto value = static_cast<unsigned char>(character);
        if (value < 0x80) result.push_back(character);
        else {
            result.push_back(static_cast<char>(0xC0 | (value >> 6)));
            result.push_back(static_cast<char>(0x80 | (value & 0x3F)));
        }
    }
    return result;
}

std::string trim(std::string value)
{
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

std::string upper(std::string value)
{
    for (char& character : value) {
        if (character >= 'a' && character <= 'z') character = static_cast<char>(character - 'a' + 'A');
    }
    return value;
}

std::string lower(std::string value)
{
    for (char& character : value) {
        if (character >= 'A' && character <= 'Z') character = static_cast<char>(character - 'A' + 'a');
    }
    return value;
}

// A quoted value up to its closing quote, otherwise the whole remainder.
std::string value(const std::string& rest)
{
    const auto text = trim(rest);
    if (!text.empty() && text.front() == '"') {
        const auto close = text.find('"', 1);
        return close == std::string::npos ? text.substr(1) : text.substr(1, close - 1);
    }
    return text;
}

// FILE "name" TYPE or FILE name TYPE: the name without its trailing file type.
std::string fileValue(const std::string& rest)
{
    const auto text = trim(rest);
    if (!text.empty() && text.front() == '"') return value(text);
    const auto space = text.find_last_of(" \t");
    return space == std::string::npos ? text : trim(text.substr(0, space));
}

bool parseTimeField(std::string_view& text, unsigned& value, bool requireSeparator)
{
    const auto end = text.data() + text.size();
    const auto [next, error] = std::from_chars(text.data(), end, value);
    if (error != std::errc{} || next == text.data()) return false;
    text.remove_prefix(static_cast<std::size_t>(next - text.data()));
    if (!requireSeparator) return true;
    if (text.empty() || text.front() != ':') return false;
    text.remove_prefix(1);
    return true;
}

bool parseTime(const std::string& text, double& seconds)
{
    unsigned minutes = 0, wholeSeconds = 0, frames = 0;
    std::string_view remaining = text;
    if (!parseTimeField(remaining, minutes, true) || !parseTimeField(remaining, wholeSeconds, true) ||
        !parseTimeField(remaining, frames, false) || !remaining.empty() || wholeSeconds > 59 || frames > 74) {
        return false;
    }
    seconds = minutes * 60.0 + wholeSeconds + frames / 75.0;
    return true;
}
}

bool CueSheetParser::ParseText(std::string text, CueSheet& sheet, std::string& error)
{
    sheet = {};
    if (text.size() >= 3 && text.compare(0, 3, "\xEF\xBB\xBF") == 0) text.erase(0, 3);
    else if (!isValidUtf8(text)) text = latin1ToUtf8(text);
    std::istringstream lines(text);
    std::string line;
    std::size_t files = 0;
    CueTrack* track = nullptr;
    bool audioTrack = false;
    bool inTrackSection = false;
    while (std::getline(lines, line)) {
        line = trim(line);
        if (line.empty()) continue;
        const auto space = line.find_first_of(" \t");
        const auto keyword = upper(line.substr(0, space));
        const auto rest = space == std::string::npos ? std::string{} : line.substr(space + 1);
        if (keyword == "FILE") {
            if (++files > 1) {
                error = "the cue sheet references more than one audio file";
                return false;
            }
            sheet.file = fileValue(rest);
        }
        else if (keyword == "TRACK") {
            std::istringstream fields(rest);
            int number = 0;
            std::string type;
            fields >> number >> type;
            audioTrack = upper(type) == "AUDIO";
            inTrackSection = true;
            if (!audioTrack) {
                track = nullptr;
                continue;
            }
            if (files == 0) {
                error = "a TRACK precedes the FILE entry";
                return false;
            }
            sheet.tracks.push_back({ number, -1, {}, {} });
            track = &sheet.tracks.back();
        }
        else if (keyword == "INDEX" && track) {
            std::istringstream fields(rest);
            int number = -1;
            std::string time;
            fields >> number >> time;
            if (number == 1 && !parseTime(time, track->start)) {
                error = "invalid INDEX 01 time '" + time + "'";
                return false;
            }
        }
        else if (inTrackSection && !track) {
            // Lines inside a non-audio (data) track describe that track, not the album.
            continue;
        }
        else if (keyword == "TITLE") {
            (track ? track->title : sheet.title) = value(rest);
        }
        else if (keyword == "PERFORMER") {
            (track ? track->performer : sheet.performer) = value(rest);
        }
        else if (keyword == "REM" && !track) {
            const auto remSpace = trim(rest).find_first_of(" \t");
            const auto remKey = upper(trim(rest).substr(0, remSpace));
            const auto remValue = remSpace == std::string::npos ? std::string{} : value(trim(rest).substr(remSpace + 1));
            if (remKey == "DATE") sheet.date = remValue;
            else if (remKey == "GENRE") sheet.genre = remValue;
            else if (remKey == "DISCNUMBER") sheet.discNumber = remValue;
        }
    }
    if (files == 0 || sheet.file.empty()) {
        error = "the cue sheet has no FILE entry";
        return false;
    }
    if (sheet.tracks.size() < 2) {
        error = "the cue sheet has fewer than two audio tracks";
        return false;
    }
    for (std::size_t index = 0; index < sheet.tracks.size(); ++index) {
        if (sheet.tracks[index].start < 0) {
            error = "track " + std::to_string(sheet.tracks[index].number) + " has no INDEX 01";
            return false;
        }
        if (index > 0 && sheet.tracks[index].start <= sheet.tracks[index - 1].start) {
            error = "track start times are not increasing";
            return false;
        }
    }
    return true;
}

bool CueSheetParser::ReadText(const std::filesystem::path& cue, std::string& text, std::string& error)
{
    std::ifstream stream(cue, std::ios::binary);
    if (!stream) {
        error = "cannot read the cue sheet";
        return false;
    }
    text.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
    if (text.size() > 1024 * 1024) {
        error = "the cue sheet is larger than 1 MiB";
        return false;
    }
    if (text.size() >= 3 && text.compare(0, 3, "\xEF\xBB\xBF") == 0) text.erase(0, 3);
    else if (!isValidUtf8(text)) text = latin1ToUtf8(text);
    return true;
}

bool CueSheetParser::Parse(const std::filesystem::path& cue, CueSheet& sheet, std::string& error)
{
    std::string text;
    return ReadText(cue, text, error) && ParseText(std::move(text), sheet, error);
}

std::optional<std::filesystem::path> CueSheetParser::ResolveAudio(const CueSheet& sheet,
    const std::vector<std::filesystem::path>& candidates)
{
    // Only the file name counts: the image must be beside its cue sheet.
    auto name = sheet.file;
    const auto separator = name.find_last_of("/\\");
    if (separator != std::string::npos) name = name.substr(separator + 1);
    const auto wanted = lower(name);
    for (const auto& candidate : candidates) {
        if (lower(CommonUtils::path_to_utf8(candidate.filename())) == wanted) return candidate;
    }
    const auto dot = wanted.find_last_of('.');
    const auto wantedStem = dot == std::string::npos ? wanted : wanted.substr(0, dot);
    std::optional<std::filesystem::path> match;
    for (const auto& candidate : candidates) {
        if (lower(CommonUtils::path_to_utf8(candidate.stem())) == wantedStem) {
            if (match) return std::nullopt;
            match = candidate;
        }
    }
    return match;
}

std::string CueSheetParser::TrackFileStem(const CueSheet& sheet, std::size_t index)
{
    const auto& track = sheet.tracks[index];
    char number[16];
    std::snprintf(number, sizeof(number), sheet.tracks.size() > 99 ? "%03d" : "%02d", track.number);
    std::string title;
    for (const char character : track.title) {
        const auto value = static_cast<unsigned char>(character);
        if (value < 0x20 || std::string_view("<>:\"/\\|?*").find(character) != std::string_view::npos) continue;
        title.push_back(character);
    }
    while (!title.empty() && (title.back() == '.' || title.back() == ' ')) title.pop_back();
    title = trim(title);
    // Keep names well inside common file-name limits without splitting a UTF-8 sequence.
    if (title.size() > 120) {
        std::size_t cut = 120;
        while (cut > 0 && (static_cast<unsigned char>(title[cut]) & 0xC0) == 0x80) --cut;
        title = trim(title.substr(0, cut));
    }
    if (title.empty()) title = std::string("Track ") + number;
    return std::string(number) + " - " + title;
}

std::vector<CueSegment> CueSheetParser::Segments(const CueSheet& sheet, const std::filesystem::path& cue)
{
    std::vector<CueSegment> segments;
    const auto total = std::to_string(sheet.tracks.size());
    for (std::size_t index = 0; index < sheet.tracks.size(); ++index) {
        const auto& track = sheet.tracks[index];
        CueSegment segment;
        segment.start = track.start;
        if (index + 1 < sheet.tracks.size()) segment.end = sheet.tracks[index + 1].start;
        segment.cueSheet = cue;
        const auto add = [&](const char* key, const std::string& text) {
            if (!text.empty()) segment.tags.emplace_back(key, text);
        };
        add("TITLE", track.title);
        add("ARTIST", track.performer.empty() ? sheet.performer : track.performer);
        add("ALBUM", sheet.title);
        add("ALBUMARTIST", sheet.performer);
        add("DATE", sheet.date);
        add("GENRE", sheet.genre);
        add("DISCNUMBER", sheet.discNumber);
        add("TRACKNUMBER", std::to_string(track.number) + "/" + total);
        segments.push_back(std::move(segment));
    }
    return segments;
}
