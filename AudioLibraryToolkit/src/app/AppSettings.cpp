#include "AppSettings.h"
#include "AlbumCollection.h"
#include "PlatformUtils.h"
#include "FFmpegRuntime.h"
#include "DuplicateReview.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <format>
#include <string>
#include <algorithm>
#include <charconv>
#include <cctype>
#include <map>
#include <sstream>
#include <vector>
#include <set>
#include <array>
#include <iomanip>
#include <random>
#include <system_error>
#include <iterator>
#include <regex>
#ifdef _WIN32
#include <windows.h>
#endif

#include <spdlog/spdlog.h>

std::shared_ptr<AppSettingsJson> AppSettingsJson::AppSettingsInstance = nullptr;

namespace fs = std::filesystem;

bool RepairCategoryOptions::Overrides::Read(const rapidjson::Value& parent, const char* key,
    std::string& error)
{
    Overrides parsed;
    bool seen = false;
    for (auto member = parent.MemberBegin(); member != parent.MemberEnd(); ++member) {
        if (std::string_view(member->name.GetString(), member->name.GetStringLength()) != key) continue;
        if (seen || !member->value.IsObject()) {
            error = std::string(key) + " must be a single object.";
            return false;
        }
        seen = true;
        for (auto category = member->value.MemberBegin(); category != member->value.MemberEnd(); ++category) {
            const std::string name(category->name.GetString(), category->name.GetStringLength());
            const auto field = std::ranges::find(Fields, name, &Field::key);
            if (field == Fields.end()) {
                error = std::string("Unknown ") + key + " category: " + name;
                return false;
            }
            auto& target = parsed.modes[field - Fields.begin()];
            if (target) {
                error = std::string("Duplicate ") + key + " category: " + name;
                return false;
            }
            Mode mode;
            if (!category->value.IsString() || !field->Parse(
                    { category->value.GetString(), category->value.GetStringLength() }, mode)) {
                error = std::string(key) + "." + name + " must be " + field->Choices() + ".";
                return false;
            }
            target = mode;
        }
    }
    *this = parsed;
    return true;
}

namespace {
fs::path pathForInspection(const fs::path& path)
{
#ifdef _WIN32
    return path.empty() ? path : fs::path(PlatformUtils::WindowsLongPath(path));
#else
    return path;
#endif
}

const std::regex& outDirectoryPattern()
{
    static const std::regex pattern(R"("OutDirectory"\s*:\s*"")");
    return pattern;
}

const std::regex& mediaDirectoryListPattern()
{
    static const std::regex pattern(R"("MediaDirectoryList"\s*:\s*\[\s*\])");
    return pattern;
}

std::optional<std::smatch> singleMatch(const std::string& text, const std::regex& pattern)
{
    auto it = std::sregex_iterator(text.begin(), text.end(), pattern);
    if (it == std::sregex_iterator()) return std::nullopt;
    std::smatch match = *it;
    if (++it != std::sregex_iterator()) return std::nullopt;
    return match;
}

bool isGuid(std::string_view value)
{
    if (value.size() != 36) return false;
    for (std::size_t index = 0; index < value.size(); ++index) {
        if (index == 8 || index == 13 || index == 18 || index == 23) {
            if (value[index] != '-') return false;
        }
        else if (!std::isxdigit(static_cast<unsigned char>(value[index]))) {
            return false;
        }
    }
    return true;
}

std::string createGuid();

// Reads a template that must parse like a configuration and leave the required paths empty for setup.
std::optional<std::string> readConfigTemplate(const fs::path& templatePath, std::string& problem)
{
    std::ifstream in(pathForInspection(templatePath), std::ios::binary);
    if (!in) {
        problem = "cannot be opened";
        return std::nullopt;
    }
    std::string text{ std::istreambuf_iterator<char>(in), {} };
    if (in.bad()) {
        problem = "cannot be read";
        return std::nullopt;
    }
    if (text.starts_with("\xEF\xBB\xBF")) text.erase(0, 3);

    auto parsed = AppSettingsJson::GetDefaultSettings();
    if (!parsed.loadFromJsonText(text)) {
        problem = "is not a valid configuration";
        return std::nullopt;
    }
    if (parsed.LogLevel < 0 || parsed.LogLevel > 6 || parsed.AlbumsSplitThreshold <= 0) {
        problem = "has an invalid LogLevel or AlbumsSplitThreshold";
        return std::nullopt;
    }
    if (!parsed.OutDirectory.empty() || !parsed.MediaDirectoryList.empty() ||
        !singleMatch(text, outDirectoryPattern()) || !singleMatch(text, mediaDirectoryListPattern())) {
        problem = "must contain exactly one empty OutDirectory and one empty MediaDirectoryList";
        return std::nullopt;
    }
    return text;
}

std::string replaceSingleMatch(const std::string& text, const std::regex& pattern, const std::string& replacement)
{
    const auto match = singleMatch(text, pattern);
    if (!match) return {};
    return text.substr(0, match->position(0)) + replacement + text.substr(match->position(0) + match->length(0));
}

bool skipJsonTrivia(const std::string& text, std::size_t& position)
{
    for (;;) {
        while (position < text.size() &&
            std::isspace(static_cast<unsigned char>(text[position])) != 0) ++position;
        if (position + 1 >= text.size() || text[position] != '/') return true;
        if (text[position + 1] == '/') {
            position += 2;
            while (position < text.size() && text[position] != '\n') ++position;
        }
        else if (text[position + 1] == '*') {
            const auto end = text.find("*/", position + 2);
            if (end == std::string::npos) return false;
            position = end + 2;
        }
        else return true;
    }
}

bool scanJsonString(const std::string& text, std::size_t& position)
{
    if (position >= text.size() || text[position] != '"') return false;
    ++position;
    while (position < text.size()) {
        if (text[position] == '"') {
            ++position;
            return true;
        }
        if (text[position] == '\\') {
            if (++position >= text.size()) return false;
        }
        ++position;
    }
    return false;
}

bool scanJsonValue(const std::string& text, std::size_t& position, std::size_t& end)
{
    if (!skipJsonTrivia(text, position) || position >= text.size()) return false;
    if (text[position] != '{' && text[position] != '[') {
        if (text[position] == '"') {
            if (!scanJsonString(text, position)) return false;
            end = position;
            return true;
        }
        const auto start = position;
        while (position < text.size() && text[position] != ',' && text[position] != '}' &&
            std::isspace(static_cast<unsigned char>(text[position])) == 0) {
            if (text[position] == '/' && position + 1 < text.size() &&
                (text[position + 1] == '/' || text[position + 1] == '*')) break;
            ++position;
        }
        end = position;
        return end > start;
    }

    std::vector<char> closers{ text[position] == '{' ? '}' : ']' };
    ++position;
    while (position < text.size() && !closers.empty()) {
        if (!skipJsonTrivia(text, position) || position >= text.size()) return false;
        if (text[position] == '"') {
            if (!scanJsonString(text, position)) return false;
            continue;
        }
        if (text[position] == '{') closers.push_back('}');
        else if (text[position] == '[') closers.push_back(']');
        else if (text[position] == '}' || text[position] == ']') {
            if (closers.back() != text[position]) return false;
            closers.pop_back();
        }
        ++position;
    }
    if (!closers.empty()) return false;
    end = position;
    return true;
}

std::string serializeJsonValue(const rapidjson::Value& value)
{
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    value.Accept(writer);
    return std::string(buffer.GetString(), buffer.GetSize());
}

struct ConfigFieldGroup { const char* field; const char* group; };
constexpr ConfigFieldGroup configFieldGroups[] {
    { "OutDirectory", "Library" }, { "MediaDirectoryList", "Library" },
    { "Incremental", "Scan" }, { "ScanTier", "Scan" }, { "CatalogExtensions", "Scan" },
    { "ScanFlacMetadataArchives", "Scan" }, { "RecursionDirectorySearchDepth", "Scan" },
    { "AlbumsSplitThreshold", "Scan" }, { "JsonBatchTargetBytes", "Scan" },
    { "MetadataSidecars", "Conversion" }, { "TagIssueResolution", "Conversion" },
    { "ParallelJobs", "Conversion" }, { "ContinueOnError", "Conversion" }, { "Playlists", "Conversion" }, { "SplitCueSheets", "Conversion" }, { "LossySources", "Conversion" }, { "ReplayGain", "Conversion" }, { "Presets", "Conversion" },
    { "RepairCategories", "Repair" },
    { "MinMatchingTracksForDuplicate", "Duplicates" }, { "SizeMatchPercentageThreshold", "Duplicates" },
    { "DuplicateDurationToleranceSeconds", "Duplicates" }, { "DuplicateFuzzyNames", "Duplicates" },
    { "DuplicateStripEditionText", "Duplicates" }, { "DuplicatePartialMatches", "Duplicates" },
    { "DuplicatePartialMinCoverage", "Duplicates" },
    { "UseAsyncMetadataReads", "Performance" }, { "MetadataScanMaxThreads", "Performance" },
    { "DecodeWorkers", "Performance" }, { "LogLevel", "Logging" }, { "FFmpeg", "Tools" }
};

bool readConversionPresets(const rapidjson::Value& value, std::vector<ConversionPreset>& presets)
{
    if (!value.IsObject()) {
        spdlog::error("Presets must be an object of named presets.");
        return false;
    }
    std::vector<ConversionPreset> parsed;
    for (auto member = value.MemberBegin(); member != value.MemberEnd(); ++member) {
        ConversionPreset preset;
        preset.Name.assign(member->name.GetString(), member->name.GetStringLength());
        const auto where = "Presets." + preset.Name;
        const bool validName = !preset.Name.empty() && preset.Name.size() <= 40 &&
            std::all_of(preset.Name.begin(), preset.Name.end(), [](char c) {
                return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                    c == '-' || c == '_' || c == '.';
            });
        if (!validName) {
            spdlog::error("Preset names must be 1-40 letters, digits, '-', '_' or '.'; got '{}'.", preset.Name);
            return false;
        }
        const auto& body = member->value;
        if (!body.IsObject() || !body.HasMember("Target") || !body["Target"].IsString() ||
            !ParseAudioTarget(body["Target"].GetString(), preset.Target)) {
            spdlog::error("{} must be an object with Target flac, mp3, opus or aac.", where);
            return false;
        }
        const auto target = preset.Target;
        for (auto field = body.MemberBegin(); field != body.MemberEnd(); ++field) {
            const std::string_view key(field->name.GetString(), field->name.GetStringLength());
            const auto& item = field->value;
            const auto fail = [&](const std::string& rule) {
                spdlog::error("{}.{} {}", where, key, rule);
                return false;
            };
            if (key == "Target") continue;
            if (key == "Mp3Quality") {
                if (target != AudioTarget::Mp3) return fail("applies only to Target mp3.");
                if (!item.IsInt() || item.GetInt() < 0 || item.GetInt() > 9) return fail("must be 0-9.");
                preset.Mp3Quality = item.GetInt();
            }
            else if (key == "BitrateKbps") {
                if (target != AudioTarget::Opus && target != AudioTarget::Aac) {
                    return fail("applies only to Target opus or aac.");
                }
                const int low = target == AudioTarget::Opus ? 6 : 32;
                const int high = target == AudioTarget::Opus ? 510 : 512;
                if (!item.IsInt() || item.GetInt() < low || item.GetInt() > high) {
                    return fail("must be " + std::to_string(low) + "-" + std::to_string(high) + " kbps.");
                }
                preset.BitrateKbps = item.GetInt();
            }
            else if (key == "MaxArtworkSize") {
                if (target != AudioTarget::Mp3) return fail("applies only to Target mp3.");
                if (!item.IsInt() || (item.GetInt() != 0 && (item.GetInt() < 64 || item.GetInt() > 8192))) {
                    return fail("must be 0 (keep original) or 64-8192.");
                }
                preset.MaxArtworkSize = item.GetInt();
            }
            else if (key == "DownmixToStereo") {
                if (!IsLossyTarget(target)) return fail("applies only to lossy targets.");
                if (!item.IsBool()) return fail("must be true or false.");
                preset.DownmixToStereo = item.GetBool();
            }
            else if (key == "ReplayGain") {
                ReplayGainMode mode{};
                if (!IsLossyTarget(target)) return fail("applies only to lossy targets.");
                if (!item.IsString() || !ParseReplayGainMode(item.GetString(), mode)) {
                    return fail("must be off, track or album.");
                }
                preset.ReplayGain = mode;
            }
            else if (key == "LossySources") {
                LossySourcePolicy policy{};
                if (!IsLossyTarget(target)) return fail("applies only to lossy targets.");
                if (!item.IsString() || !ParseLossySourcePolicy(item.GetString(), policy)) {
                    return fail("must be skip, copy or transcode.");
                }
                preset.LossySources = policy;
            }
            else {
                return fail("is not a preset setting (Target, Mp3Quality, BitrateKbps, MaxArtworkSize, "
                    "DownmixToStereo, ReplayGain, LossySources).");
            }
        }
        parsed.push_back(std::move(preset));
    }
    presets = std::move(parsed);
    return true;
}

bool flattenConfiguration(rapidjson::Document& doc)
{
    auto& allocator = doc.GetAllocator();
    std::set<std::string> groups;
    for (const auto& field : configFieldGroups) groups.emplace(field.group);
    for (const auto& group : groups) {
        if (doc.HasMember(group.c_str()) && !doc[group.c_str()].IsObject()) {
            spdlog::error("Configuration group {} must be an object.", group);
            return false;
        }
    }
    for (const auto& field : configFieldGroups) {
        if (!doc.HasMember(field.group) || !doc[field.group].HasMember(field.field)) continue;
        const auto& value = doc[field.group][field.field];
        // A grouped edit overrides the corresponding legacy key until explicit migration relocates it.
        rapidjson::Value copy(value, allocator);
        if (doc.HasMember(field.field)) doc[field.field] = std::move(copy);
        else doc.AddMember(rapidjson::Value(field.field, allocator), copy, allocator);
    }
    return true;
}

void groupConfiguration(rapidjson::Document& doc)
{
    auto& allocator = doc.GetAllocator();
    for (const auto& field : configFieldGroups) {
        if (!doc.HasMember(field.field)) continue;
        if (!doc.HasMember(field.group)) {
            doc.AddMember(rapidjson::Value(field.group, allocator),
                rapidjson::Value(rapidjson::kObjectType), allocator);
        }
        rapidjson::Value value(doc[field.field], allocator);
        doc[field.group].AddMember(rapidjson::Value(field.field, allocator), value, allocator);
        doc.RemoveMember(field.field);
    }
}

struct ConfigTextMember
{
    std::string key;
    std::string text;
    std::size_t textStart;
    std::size_t valueStart;
    std::size_t valueEnd;
};

bool configTextMembers(const std::string& source, std::vector<ConfigTextMember>& members)
{
    std::size_t position = 0;
    if (!skipJsonTrivia(source, position) || position >= source.size() || source[position++] != '{') return false;
    for (;;) {
        const auto start = position;
        if (!skipJsonTrivia(source, position) || position >= source.size()) return false;
        if (source[position] == '}') return true;
        const auto keyStart = position;
        if (!scanJsonString(source, position)) return false;
        rapidjson::Document key;
        key.Parse(source.data() + keyStart, position - keyStart);
        if (key.HasParseError() || !key.IsString()) return false;
        if (!skipJsonTrivia(source, position) || source[position++] != ':') return false;
        if (!skipJsonTrivia(source, position)) return false;
        const auto valueStart = position;
        std::size_t valueEnd;
        if (!scanJsonValue(source, position, valueEnd) || !skipJsonTrivia(source, position)) return false;
        members.push_back({ key.GetString(), source.substr(start, position - start), start,
            valueStart - start, valueEnd - start });
        if (source[position] == '}') return true;
        if (source[position++] != ',') return false;
    }
}

bool addMissingLibraryIds(const std::string& source, std::string& result, bool& changed)
{
    std::vector<ConfigTextMember> rootMembers;
    if (!configTextMembers(source, rootMembers)) return false;
    std::optional<std::size_t> arrayStart;
    for (const auto& member : rootMembers) {
        if (member.key == "MediaDirectoryList") {
            arrayStart = member.textStart + member.valueStart;
            break;
        }
        if (member.key == "Library") {
            const auto groupText = member.text.substr(member.valueStart, member.valueEnd - member.valueStart);
            std::vector<ConfigTextMember> libraryMembers;
            if (!configTextMembers(groupText, libraryMembers)) return false;
            const auto libraries = std::ranges::find(libraryMembers, "MediaDirectoryList",
                &ConfigTextMember::key);
            if (libraries != libraryMembers.end()) {
                arrayStart = member.textStart + member.valueStart + libraries->textStart + libraries->valueStart;
                break;
            }
        }
    }
    result = source;
    changed = false;
    if (!arrayStart || *arrayStart >= source.size() || source[*arrayStart] != '[') return true;

    struct Insertion { std::size_t position; std::string text; };
    std::vector<Insertion> insertions;
    std::size_t position = *arrayStart + 1;
    for (;;) {
        if (!skipJsonTrivia(source, position) || position >= source.size()) return false;
        if (source[position] == ']') break;
        const auto itemStart = position;
        std::size_t itemEnd = position;
        if (!scanJsonValue(source, position, itemEnd)) return false;
        if (source[itemStart] == '{') {
            rapidjson::Document object;
            object.Parse<rapidjson::kParseCommentsFlag>(source.data() + itemStart, itemEnd - itemStart);
            if (object.HasParseError() || !object.IsObject()) return false;
            if (!object.HasMember("LibraryId")) {
                const std::string itemText(source.data() + itemStart, itemEnd - itemStart);
                std::vector<ConfigTextMember> members;
                if (!configTextMembers(itemText, members)) return false;
                const auto id = createGuid();
                if (members.empty()) {
                    insertions.push_back({ itemEnd - 1, "\n      \"LibraryId\": \"" + id + "\"\n    " });
                }
                else {
                    const auto& last = members.back();
                    auto afterValue = itemStart + last.textStart + last.valueEnd;
                    if (!skipJsonTrivia(source, afterValue) || afterValue >= source.size()) return false;
                    if (source[afterValue] != ',') {
                        insertions.push_back({ itemStart + last.textStart + last.valueEnd, "," });
                    }
                    insertions.push_back({ itemEnd - 1, "\n      \"LibraryId\": \"" + id + "\"\n    " });
                }
            }
        }
        position = itemEnd;
        if (!skipJsonTrivia(source, position) || position >= source.size()) return false;
        if (source[position] == ']') break;
        if (source[position++] != ',') return false;
    }
    std::sort(insertions.begin(), insertions.end(), [](const Insertion& left, const Insertion& right) {
        return left.position > right.position;
    });
    for (const auto& insertion : insertions) {
        result.insert(insertion.position, insertion.text);
    }
    changed = !insertions.empty();
    return true;
}

std::string textObject(const std::vector<std::string>& members)
{
    std::string result = "{";
    for (const auto& member : members) {
        if (result.size() > 1) result += "\n,";
        result += member;
    }
    return result + "\n}";
}

// Relocate member text, including its comments and unknown nested keys, instead of serializing user values.
bool regroupConfigurationText(const std::string& source, std::string& result)
{
    std::vector<ConfigTextMember> members;
    if (!configTextMembers(source, members)) return false;
    std::map<std::string, std::vector<std::string>> additions;
    std::set<std::string> groupNames;
    for (const auto& field : configFieldGroups) groupNames.emplace(field.group);
    std::vector<ConfigTextMember> retained;
    rapidjson::Document parsedSource;
    parsedSource.Parse<rapidjson::kParseCommentsFlag>(source.c_str());
    const bool hasAsync = parsedSource.HasMember("UseAsyncMetadataReads") ||
        (parsedSource.HasMember("Performance") && parsedSource["Performance"].IsObject() &&
            parsedSource["Performance"].HasMember("UseAsyncMetadataReads"));
    for (auto& member : members) {
        if (member.key == "ExtraAudioQualityMetrics") continue;
        if (member.key == "UseAsyncFFmpegCalls" && !hasAsync) {
            std::size_t keyStart = 0;
            if (!skipJsonTrivia(member.text, keyStart)) return false;
            const auto oldLength = std::string("\"UseAsyncFFmpegCalls\"").size();
            member.text.replace(keyStart, oldLength, "\"UseAsyncMetadataReads\"");
            member.key = "UseAsyncMetadataReads";
        }
        const auto field = std::ranges::find(configFieldGroups, member.key, &ConfigFieldGroup::field);
        if (field != std::end(configFieldGroups)) additions[field->group].push_back(member.text);
        else retained.push_back(std::move(member));
    }
    std::vector<std::string> output;
    for (auto& member : retained) {
        if (groupNames.contains(member.key) && additions.contains(member.key)) {
            const auto object = member.text.substr(member.valueStart, member.valueEnd - member.valueStart);
            std::vector<ConfigTextMember> children;
            if (!configTextMembers(object, children)) return false;
            std::set<std::string> existing;
            std::vector<std::string> combined;
            for (const auto& child : children) {
                existing.insert(child.key);
                combined.push_back(child.text);
            }
            for (const auto& addition : additions[member.key]) {
                std::vector<ConfigTextMember> parsed;
                if (!configTextMembers("{" + addition + "\n}", parsed)) return false;
                if (!existing.contains(parsed.front().key)) combined.push_back(addition);
            }
            member.text.replace(member.valueStart, member.valueEnd - member.valueStart, textObject(combined));
            additions.erase(member.key);
        }
        output.push_back(member.text);
    }
    for (const auto& [group, values] : additions) {
        output.push_back("\n  \"" + group + "\": " + textObject(values));
    }
    std::size_t rootStart = 0;
    if (!skipJsonTrivia(source, rootStart)) return false;
    auto rootPosition = rootStart;
    std::size_t rootEnd = 0;
    if (!scanJsonValue(source, rootPosition, rootEnd)) return false;
    result = source.substr(0, rootStart) + textObject(output) + source.substr(rootEnd);
    if (result.empty() || result.back() != '\n') result += '\n';
    return true;
}

rapidjson::Value resamplerJson(const ResamplerSettings& settings, rapidjson::Document::AllocatorType& allocator)
{
    rapidjson::Value value(rapidjson::kObjectType);
    value.AddMember("Engine", rapidjson::Value(settings.Engine.c_str(), allocator), allocator);
    value.AddMember("DitherMethod", rapidjson::Value(settings.DitherMethod.c_str(), allocator), allocator);
    value.AddMember("FilterSize", settings.FilterSize, allocator);
    value.AddMember("PhaseShift", settings.PhaseShift, allocator);
    value.AddMember("LinearInterpolation", settings.LinearInterpolation, allocator);
    value.AddMember("ExactRational", settings.ExactRational, allocator);
    value.AddMember("Cutoff", settings.Cutoff, allocator);
    value.AddMember("Precision", settings.Precision, allocator);
    return value;
}

rapidjson::Value encoderOptionsJson(const std::map<std::string, int>& options,
    rapidjson::Document::AllocatorType& allocator)
{
    rapidjson::Value value(rapidjson::kObjectType);
    for (const auto& [key, setting] : options)
        value.AddMember(rapidjson::Value(key.c_str(), allocator), rapidjson::Value(setting), allocator);
    return value;
}

rapidjson::Value flacJson(const FlacFormatSettings& settings, rapidjson::Document::AllocatorType& allocator)
{
    const auto text = [&](const std::string& value) { return rapidjson::Value(value.c_str(), allocator); };
    rapidjson::Value flac(rapidjson::kObjectType);
    flac.AddMember("SampleRateMode", text(settings.SampleRateMode), allocator);
    flac.AddMember("SampleRateHz", settings.SampleRateHz, allocator);
    flac.AddMember("BitDepthMode", text(settings.BitDepthMode), allocator);
    flac.AddMember("BitsPerSample", settings.BitsPerSample, allocator);
    rapidjson::Value channels(rapidjson::kObjectType);
    channels.AddMember("Downmix", text(settings.Channels.Downmix), allocator);
    channels.AddMember("MatrixEncoding", text(settings.Channels.MatrixEncoding), allocator);
    channels.AddMember("CenterMixLevel", settings.Channels.CenterMixLevel, allocator);
    channels.AddMember("SurroundMixLevel", settings.Channels.SurroundMixLevel, allocator);
    channels.AddMember("LfeMixLevel", settings.Channels.LfeMixLevel, allocator);
    channels.AddMember("AssumeLayout", text(settings.Channels.AssumeLayout), allocator);
    flac.AddMember("Channels", channels, allocator);
    flac.AddMember("CompressionLevel", settings.CompressionLevel, allocator);
    rapidjson::Value encoder(rapidjson::kObjectType);
    encoder.AddMember("FrameSize", settings.Encoder.FrameSize, allocator);
    flac.AddMember("Encoder", encoder, allocator);
    flac.AddMember("ExtraEncoderOptions", encoderOptionsJson(settings.ExtraEncoderOptions, allocator), allocator);
    flac.AddMember("ExistingFlac", text(settings.ExistingFlac), allocator);
    rapidjson::Value sources(rapidjson::kObjectType), extraFormats(rapidjson::kArrayType);
    for (const auto& extension : settings.Sources.ExtraFormats) extraFormats.PushBack(text(extension), allocator);
    sources.AddMember("ExtraFormats", extraFormats, allocator);
    sources.AddMember("LossySources", text(settings.Sources.LossySources), allocator);
    sources.AddMember("Hdcd", settings.Sources.Hdcd, allocator);
    sources.AddMember("RemovePreEmphasis", settings.Sources.RemovePreEmphasis, allocator);
    sources.AddMember("DsdSampleRateHz", settings.Sources.DsdSampleRateHz, allocator);
    sources.AddMember("DsdGainDb", settings.Sources.DsdGainDb, allocator);
    sources.AddMember("DsdLowPassHz", settings.Sources.DsdLowPassHz, allocator);
    flac.AddMember("Sources", sources, allocator);
    rapidjson::Value tags(rapidjson::kObjectType);
    tags.AddMember("NormalizeKeys", settings.Tags.NormalizeKeys, allocator);
    tags.AddMember("EncoderTag", text(settings.Tags.EncoderTag), allocator);
    tags.AddMember("ReplayGain", text(settings.Tags.ReplayGain), allocator);
    flac.AddMember("Tags", tags, allocator);
    flac.AddMember("Cue", text(settings.Cue), allocator);
    rapidjson::Value artwork(rapidjson::kObjectType);
    artwork.AddMember("MaxSize", settings.Artwork.MaxSize, allocator);
    artwork.AddMember("JpegQuality", settings.Artwork.JpegQuality, allocator);
    artwork.AddMember("FrontCoverOnly", settings.Artwork.FrontCoverOnly, allocator);
    artwork.AddMember("EmbedFolderArt", settings.Artwork.EmbedFolderArt, allocator);
    flac.AddMember("Artwork", artwork, allocator);
    flac.AddMember("Resampler", resamplerJson(settings.Resampler, allocator), allocator);
    return flac;
}

rapidjson::Value ffmpegJson(const FFmpegToolSettings& settings, rapidjson::Document::AllocatorType& allocator)
{
    rapidjson::Value value(rapidjson::kObjectType), mp3(rapidjson::kObjectType);
    value.AddMember("Executable", rapidjson::Value(PlatformUtils::WideToUTF8(settings.Executable).c_str(), allocator), allocator);
    auto flac = flacJson(settings.Flac, allocator);
    mp3.AddMember("SampleRateHz", settings.Mp3.SampleRateHz, allocator);
    mp3.AddMember("FallbackSampleRateHz", settings.Mp3.FallbackSampleRateHz, allocator);
    mp3.AddMember("VbrQuality", settings.Mp3.VbrQuality, allocator);
    mp3.AddMember("MaxArtworkSize", settings.Mp3.MaxArtworkSize, allocator);
    mp3.AddMember("ArtworkJpegQuality", settings.Mp3.ArtworkJpegQuality, allocator);
    mp3.AddMember("Resampler", resamplerJson(settings.Mp3.Resampler, allocator), allocator);
    mp3.AddMember("ExtraEncoderOptions", encoderOptionsJson(settings.Mp3.ExtraEncoderOptions, allocator), allocator);
    value.AddMember("Flac", flac, allocator);
    value.AddMember("Mp3", mp3, allocator);
    rapidjson::Value opus(rapidjson::kObjectType), aac(rapidjson::kObjectType);
    opus.AddMember("BitrateKbps", settings.Opus.BitrateKbps, allocator);
    opus.AddMember("Vbr", rapidjson::Value(settings.Opus.Vbr.c_str(), allocator), allocator);
    opus.AddMember("CompressionLevel", settings.Opus.CompressionLevel, allocator);
    opus.AddMember("Resampler", resamplerJson(settings.Opus.Resampler, allocator), allocator);
    aac.AddMember("BitrateKbps", settings.Aac.BitrateKbps, allocator);
    aac.AddMember("SampleRateHz", settings.Aac.SampleRateHz, allocator);
    aac.AddMember("FallbackSampleRateHz", settings.Aac.FallbackSampleRateHz, allocator);
    aac.AddMember("Resampler", resamplerJson(settings.Aac.Resampler, allocator), allocator);
    value.AddMember("Opus", opus, allocator);
    value.AddMember("Aac", aac, allocator);
    rapidjson::Value probe(rapidjson::kObjectType);
    probe.AddMember("SizeBytes", settings.ProbeSizeBytes, allocator);
    probe.AddMember("AnalyzeDurationMicroseconds", settings.ProbeAnalyzeDurationMicroseconds, allocator);
    value.AddMember("Probe", probe, allocator);
    rapidjson::Value analysis(rapidjson::kObjectType);
    analysis.AddMember("TruePeak", settings.AnalysisTruePeak, allocator);
    analysis.AddMember("SilenceThresholdDbfs", settings.AnalysisSilenceThresholdDbfs, allocator);
    value.AddMember("Analysis", analysis, allocator);
    return value;
}

bool readFFmpegSettings(const rapidjson::Value& value, FFmpegToolSettings& settings, std::string* errorText = nullptr)
{
    const auto fail = [errorText](const std::string& error) {
        spdlog::error("Tools.FFmpeg: {}", error);
        if (errorText) *errorText = error;
        return false;
    };
    const auto integer = [&](const rapidjson::Value& object, const char* key, int& target, int min, int max) {
        if (!object.HasMember(key)) return true;
        const auto& v = object[key];
        if (!v.IsInt() || v.GetInt() < min || v.GetInt() > max)
            return fail(std::string(key) + " must be an integer in [" + std::to_string(min) + ", " + std::to_string(max) + "].");
        target = v.GetInt();
        return true;
    };
    const auto number = [&](const rapidjson::Value& object, const char* key, double& target, double min, double max) {
        if (!object.HasMember(key)) return true;
        const auto& v = object[key];
        if (!v.IsNumber() || !(v.GetDouble() >= min && v.GetDouble() <= max))
            return fail(std::string(key) + " is outside the supported numeric range.");
        target = v.GetDouble();
        return true;
    };
    const auto boolean = [&](const rapidjson::Value& object, const char* key, bool& target) {
        if (!object.HasMember(key)) return true;
        if (!object[key].IsBool()) return fail(std::string(key) + " must be boolean.");
        target = object[key].GetBool();
        return true;
    };
    const auto choice = [&](const rapidjson::Value& object, const char* key, std::string& target,
        const std::set<std::string>& choices) {
        if (!object.HasMember(key)) return true;
        const auto& v = object[key];
        if (!v.IsString() || !choices.contains(std::string(v.GetString(), v.GetStringLength())))
            return fail(std::string(key) + " has an unsupported value.");
        target.assign(v.GetString(), v.GetStringLength());
        return true;
    };
    const auto resampler = [&](const rapidjson::Value& object, ResamplerSettings& target) {
        if (!object.HasMember("Resampler")) return true;
        const auto& r = object["Resampler"];
        if (!r.IsObject()) return fail("Resampler must be an object.");
        return choice(r, "Engine", target.Engine, { "swr", "soxr" }) &&
            choice(r, "DitherMethod", target.DitherMethod, { "none", "rectangular", "triangular", "triangular_hp",
                "lipshitz", "shibata", "low_shibata", "high_shibata", "f_weighted", "modified_e_weighted", "improved_e_weighted" }) &&
            integer(r, "FilterSize", target.FilterSize, 0, 1024) &&
            integer(r, "PhaseShift", target.PhaseShift, 0, 24) &&
            boolean(r, "LinearInterpolation", target.LinearInterpolation) &&
            boolean(r, "ExactRational", target.ExactRational) &&
            number(r, "Cutoff", target.Cutoff, 0, 1) && number(r, "Precision", target.Precision, 15, 33);
    };
    const auto extras = [&](const rapidjson::Value& object, std::map<std::string, int>& target, bool flac) {
        if (!object.HasMember("ExtraEncoderOptions")) return true;
        const auto& e = object["ExtraEncoderOptions"];
        if (!e.IsObject()) return fail("ExtraEncoderOptions must be a key/integer-value object.");
        const std::map<std::string, std::pair<int, int>> allowed = flac
            ? std::map<std::string, std::pair<int, int>> {
                { "lpc_coeff_precision", {0, 15} }, { "lpc_type", {-1, 3} }, { "lpc_passes", {1, 64} },
                { "min_partition_order", {-1, 8} }, { "max_partition_order", {-1, 8} },
                { "prediction_order_method", {-1, 5} }, { "ch_mode", {-1, 3} },
                { "exact_rice_parameters", {0, 1} }, { "multi_dim_quant", {0, 1} },
                { "min_prediction_order", {-1, 32} }, { "max_prediction_order", {-1, 32} } }
            : std::map<std::string, std::pair<int, int>> {
                { "reservoir", {0, 1} }, { "joint_stereo", {0, 1} }, { "copyright", {0, 1} },
                { "original", {0, 1} }, { "cutoff", {0, 24000} } };
        std::map<std::string, int> parsed;
        for (auto member = e.MemberBegin(); member != e.MemberEnd(); ++member) {
            const std::string key(member->name.GetString(), member->name.GetStringLength());
            const auto range = allowed.find(key);
            if (range == allowed.end()) return fail("Unsupported encoder option " + key + ".");
            int setting = 0;
            if (!integer(e, key.c_str(), setting, range->second.first, range->second.second)) return false;
            if (!parsed.emplace(key, setting).second) return fail("Duplicate encoder option " + key + ".");
        }
        for (const auto* suffix : { "partition_order", "prediction_order" }) {
            const auto min = parsed.find(std::string("min_") + suffix), max = parsed.find(std::string("max_") + suffix);
            if (min != parsed.end() && max != parsed.end() && min->second >= 0 && max->second >= 0 &&
                min->second > max->second) return fail("Minimum encoder order exceeds maximum.");
        }
        target = std::move(parsed);
        return true;
    };
    if (!value.IsObject()) return fail("must be an object.");
    if (value.HasMember("Executable")) {
        const auto& e = value["Executable"];
        if (!e.IsString()) return fail("Executable must be a string.");
        const auto selection = CommonUtils::utf8ToWstring(std::string(e.GetString(), e.GetStringLength()));
        if (!FFmpegRuntime::IsValidSelection(selection)) return fail("Executable must be bundled or an absolute executable path.");
        settings.Executable = FFmpegRuntime::IsBundledSelection(selection) ? L"bundled" : selection;
    }
    if (value.HasMember("Flac")) {
        const auto& f = value["Flac"];
        if (!f.IsObject()) return fail("Flac must be an object.");
        auto& flac = settings.Flac;
        const auto nested = [&](const char* key, const rapidjson::Value*& out) {
            out = nullptr;
            if (!f.HasMember(key)) return true;
            if (!f[key].IsObject()) return fail(std::string(key) + " must be an object.");
            out = &f[key];
            return true;
        };
        if (!choice(f, "SampleRateMode", flac.SampleRateMode, { "fixed", "keep", "cap", "family" }) ||
            !integer(f, "SampleRateHz", flac.SampleRateHz, 8000, 655350) ||
            !choice(f, "BitDepthMode", flac.BitDepthMode, { "fixed", "keep", "cap" }) ||
            !integer(f, "BitsPerSample", flac.BitsPerSample, 16, 24)) return false;
        if (flac.BitsPerSample != 16 && flac.BitsPerSample != 24)
            return fail("Invalid FLAC profile; BitsPerSample supports 16 or 24.");
        if (!integer(f, "CompressionLevel", flac.CompressionLevel, -1, 12) ||
            !choice(f, "ExistingFlac", flac.ExistingFlac, { "reencode", "copy-matching", "keep-format" }) ||
            !choice(f, "Cue", flac.Cue, { "keep", "embed", "split" }) ||
            !resampler(f, flac.Resampler) || !extras(f, flac.ExtraEncoderOptions, true)) return false;
        const rapidjson::Value* section = nullptr;
        if (!nested("Channels", section)) return false;
        if (section &&
            (!choice(*section, "Downmix", flac.Channels.Downmix, { "keep", "stereo" }) ||
                !choice(*section, "MatrixEncoding", flac.Channels.MatrixEncoding, { "none", "dolby", "dplii" }) ||
                !number(*section, "CenterMixLevel", flac.Channels.CenterMixLevel, 0, 1) ||
                !number(*section, "SurroundMixLevel", flac.Channels.SurroundMixLevel, 0, 1) ||
                !number(*section, "LfeMixLevel", flac.Channels.LfeMixLevel, 0, 1) ||
                !choice(*section, "AssumeLayout", flac.Channels.AssumeLayout, { "auto", "mono", "stereo", "2.1", "3.0",
                    "3.1", "4.0", "quad", "4.1", "5.0", "5.1", "6.0", "6.1", "7.0", "7.1" }))) return false;
        if (!nested("Encoder", section)) return false;
        if (section && !integer(*section, "FrameSize", flac.Encoder.FrameSize, 0, 65535)) return false;
        if (flac.Encoder.FrameSize != 0 && flac.Encoder.FrameSize < 16)
            return fail("FrameSize must be 0 (FFmpeg default) or 16-65535 samples.");
        if (!nested("Sources", section)) return false;
        if (section) {
            if (section->HasMember("ExtraFormats")) {
                const auto& list = (*section)["ExtraFormats"];
                if (!list.IsArray()) return fail("ExtraFormats must be an array of file extensions.");
                static const std::set<std::string> supported{ ".aif", ".aiff", ".aifc", ".tta", ".shn", ".tak", ".w64",
                    ".caf", ".rf64", ".mlp", ".thd", ".mka" };
                std::vector<std::string> extensions;
                for (const auto& item : list.GetArray()) {
                    if (!item.IsString()) return fail("ExtraFormats must contain only strings.");
                    std::string extension(item.GetString(), item.GetStringLength());
                    std::transform(extension.begin(), extension.end(), extension.begin(),
                        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                    if (!supported.contains(extension))
                        return fail("Unsupported ExtraFormats entry " + extension + " (lowercase, with a leading dot).");
                    if (std::find(extensions.begin(), extensions.end(), extension) != extensions.end())
                        return fail("Duplicate ExtraFormats entry " + extension + ".");
                    extensions.push_back(std::move(extension));
                }
                flac.Sources.ExtraFormats = std::move(extensions);
            }
            if (!choice(*section, "LossySources", flac.Sources.LossySources, { "copy", "skip" }) ||
                !boolean(*section, "Hdcd", flac.Sources.Hdcd) ||
                !boolean(*section, "RemovePreEmphasis", flac.Sources.RemovePreEmphasis) ||
                !integer(*section, "DsdSampleRateHz", flac.Sources.DsdSampleRateHz, 0, 705600) ||
                !number(*section, "DsdGainDb", flac.Sources.DsdGainDb, -24, 24) ||
                !integer(*section, "DsdLowPassHz", flac.Sources.DsdLowPassHz, 0, 96000)) return false;
            if (flac.Sources.DsdSampleRateHz != 0 && flac.Sources.DsdSampleRateHz < 8000)
                return fail("DsdSampleRateHz must be 0 (follow the sample-rate mode) or 8000-705600.");
        }
        if (!nested("Tags", section)) return false;
        if (section &&
            (!boolean(*section, "NormalizeKeys", flac.Tags.NormalizeKeys) ||
                !choice(*section, "EncoderTag", flac.Tags.EncoderTag, { "keep", "remove" }) ||
                !choice(*section, "ReplayGain", flac.Tags.ReplayGain, { "keep", "strip", "track", "album" }))) return false;
        if (!nested("Artwork", section)) return false;
        if (section &&
            (!integer(*section, "MaxSize", flac.Artwork.MaxSize, 0, 8192) ||
                !integer(*section, "JpegQuality", flac.Artwork.JpegQuality, 1, 31) ||
                !boolean(*section, "FrontCoverOnly", flac.Artwork.FrontCoverOnly) ||
                !boolean(*section, "EmbedFolderArt", flac.Artwork.EmbedFolderArt))) return false;
        if (flac.Artwork.MaxSize != 0 && flac.Artwork.MaxSize < 64)
            return fail("Artwork.MaxSize must be 0 (keep original artwork) or 64-8192 pixels.");
    }
    if (value.HasMember("Mp3")) {
        const auto& m = value["Mp3"];
        if (!m.IsObject()) return fail("Mp3 must be an object.");
        const std::set<int> rates{ 8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000 };
        if (!integer(m, "SampleRateHz", settings.Mp3.SampleRateHz, 0, 48000) ||
            !integer(m, "FallbackSampleRateHz", settings.Mp3.FallbackSampleRateHz, 8000, 48000) ||
            !integer(m, "VbrQuality", settings.Mp3.VbrQuality, 0, 9) ||
            !integer(m, "MaxArtworkSize", settings.Mp3.MaxArtworkSize, 0, 8192) ||
            !integer(m, "ArtworkJpegQuality", settings.Mp3.ArtworkJpegQuality, 1, 31) ||
            !resampler(m, settings.Mp3.Resampler) || !extras(m, settings.Mp3.ExtraEncoderOptions, false)) return false;
        if ((settings.Mp3.SampleRateHz != 0 && !rates.contains(settings.Mp3.SampleRateHz)) ||
            !rates.contains(settings.Mp3.FallbackSampleRateHz)) return fail("Unsupported MP3 sample rate.");
        if (settings.Mp3.MaxArtworkSize != 0 && settings.Mp3.MaxArtworkSize < 64)
            return fail("MaxArtworkSize must be 0 (keep original artwork) or 64-8192 pixels.");
    }
    if (value.HasMember("Opus")) {
        const auto& o = value["Opus"];
        if (!o.IsObject()) return fail("Opus must be an object.");
        if (!integer(o, "BitrateKbps", settings.Opus.BitrateKbps, 6, 510) ||
            !choice(o, "Vbr", settings.Opus.Vbr, { "on", "constrained", "off" }) ||
            !integer(o, "CompressionLevel", settings.Opus.CompressionLevel, 0, 10) ||
            !resampler(o, settings.Opus.Resampler)) return false;
    }
    if (value.HasMember("Aac")) {
        const auto& a = value["Aac"];
        if (!a.IsObject()) return fail("Aac must be an object.");
        const std::set<int> rates{ 8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 48000, 64000, 88200, 96000 };
        if (!integer(a, "BitrateKbps", settings.Aac.BitrateKbps, 32, 512) ||
            !integer(a, "SampleRateHz", settings.Aac.SampleRateHz, 0, 96000) ||
            !integer(a, "FallbackSampleRateHz", settings.Aac.FallbackSampleRateHz, 8000, 96000) ||
            !resampler(a, settings.Aac.Resampler)) return false;
        if ((settings.Aac.SampleRateHz != 0 && !rates.contains(settings.Aac.SampleRateHz)) ||
            !rates.contains(settings.Aac.FallbackSampleRateHz)) return fail("Unsupported AAC sample rate.");
    }
    if (value.HasMember("Analysis")) {
        const auto& a = value["Analysis"];
        if (!a.IsObject()) return fail("Analysis must be an object.");
        if (!boolean(a, "TruePeak", settings.AnalysisTruePeak) ||
            !number(a, "SilenceThresholdDbfs", settings.AnalysisSilenceThresholdDbfs, -120, 0)) return false;
    }
    if (value.HasMember("Probe")) {
        const auto& p = value["Probe"];
        if (!p.IsObject()) return fail("Probe must be an object.");
        if (!integer(p, "SizeBytes", settings.ProbeSizeBytes, 32, 2147483647) ||
            !integer(p, "AnalyzeDurationMicroseconds", settings.ProbeAnalyzeDurationMicroseconds, 0, 2147483647)) return false;
    }
    return true;
}

// The whitespace that starts the line holding `position`, or `fallback` when other text precedes it on that line.
std::string lineIndent(const std::string& text, std::size_t position, const std::string& fallback)
{
    const auto lineBreak = position == 0 ? std::string::npos : text.rfind('\n', position - 1);
    const auto begin = lineBreak == std::string::npos ? std::size_t{ 0 } : lineBreak + 1;
    for (auto index = begin; index < position; ++index) {
        if (text[index] != ' ' && text[index] != '\t') return fallback;
    }
    return text.substr(begin, position - begin);
}

// Applies `patch` to the JSON object in `source` as text edits, so comments, unknown members and unchanged text
// survive. A patch object over an existing object is merged member by member; any other patch value replaces the
// existing value as a whole (arrays are not merged). `baseIndent` is the indentation of the line that holds the object
// and `lineBreak` the file's line-break style, both used only to lay out members the patch adds.
bool patchObjectText(const std::string& source, const rapidjson::Value& patch, const std::string& baseIndent,
    const std::string& lineBreak, std::string& result)
{
    struct MemberSpan {
        std::string key;
        std::size_t keyStart;
        std::size_t valueStart;
        std::size_t valueEnd;
    };
    struct TextEdit {
        std::size_t start;
        std::size_t end;
        std::string text;
    };
    if (!patch.IsObject()) return false;
    std::size_t position = 0;
    if (!skipJsonTrivia(source, position) || position >= source.size() || source[position] != '{') return false;
    const auto objectStart = position++;
    std::vector<MemberSpan> members;
    std::set<std::string> seenKeys;
    std::size_t objectEnd = std::string::npos;
    for (;;) {
        if (!skipJsonTrivia(source, position) || position >= source.size()) return false;
        if (source[position] == '}') {
            objectEnd = position;
            break;
        }
        const auto keyStart = position;
        if (!scanJsonString(source, position)) return false;
        rapidjson::Document keyDocument;
        keyDocument.Parse(source.data() + keyStart, position - keyStart);
        if (keyDocument.HasParseError() || !keyDocument.IsString()) return false;
        std::string key(keyDocument.GetString(), keyDocument.GetStringLength());
        if (!seenKeys.insert(key).second) return false;
        if (!skipJsonTrivia(source, position) || position >= source.size() || source[position++] != ':')
            return false;
        if (!skipJsonTrivia(source, position)) return false;
        const auto valueStart = position;
        std::size_t valueEnd = valueStart;
        if (!scanJsonValue(source, position, valueEnd)) return false;
        members.push_back({ std::move(key), keyStart, valueStart, valueEnd });
        position = valueEnd;
        if (!skipJsonTrivia(source, position) || position >= source.size()) return false;
        if (source[position] == ',') {
            ++position;
            continue;
        }
        if (source[position] == '}') {
            objectEnd = position;
            break;
        }
        return false;
    }
    if (objectEnd == std::string::npos) return false;

    const std::string childIndent = baseIndent + "  ";
    std::map<std::string, std::size_t> memberByKey;
    for (std::size_t index = 0; index < members.size(); ++index) memberByKey.emplace(members[index].key, index);
    std::set<std::string> patchKeys;
    std::vector<TextEdit> edits;
    std::vector<std::pair<std::string, const rapidjson::Value*>> additions;
    for (auto member = patch.MemberBegin(); member != patch.MemberEnd(); ++member) {
        std::string key(member->name.GetString(), member->name.GetStringLength());
        if (!patchKeys.insert(key).second) return false;
        const auto existing = memberByKey.find(key);
        if (existing == memberByKey.end()) {
            additions.emplace_back(std::move(key), &member->value);
            continue;
        }
        const auto& span = members[existing->second];
        std::string replacement;
        if (member->value.IsObject() && source[span.valueStart] == '{' && key != "ExtraEncoderOptions" &&
            key != "Presets") {
            if (!patchObjectText(source.substr(span.valueStart, span.valueEnd - span.valueStart), member->value,
                    lineIndent(source, span.keyStart, childIndent), lineBreak, replacement)) {
                return false;
            }
        }
        else {
            replacement = serializeJsonValue(member->value);
        }
        edits.push_back({ span.valueStart, span.valueEnd, std::move(replacement) });
    }

    if (!additions.empty()) {
        const auto memberIndent = members.empty() ? childIndent
            : lineIndent(source, members.back().keyStart, childIndent);
        std::string insertion;
        for (std::size_t index = 0; index < additions.size(); ++index) {
            rapidjson::StringBuffer keyBuffer;
            rapidjson::Writer<rapidjson::StringBuffer> keyWriter(keyBuffer);
            keyWriter.String(additions[index].first.data(),
                static_cast<rapidjson::SizeType>(additions[index].first.size()));
            if (index > 0) insertion += ",";
            insertion += lineBreak + memberIndent + keyBuffer.GetString() + ": " +
                serializeJsonValue(*additions[index].second);
        }
        // New members go after the last member's text, including any trailing comment, and before the closing brace.
        const auto afterLastMember = members.empty() ? objectStart + 1 : members.back().valueEnd;
        auto insertAt = objectEnd;
        while (insertAt > afterLastMember && std::isspace(static_cast<unsigned char>(source[insertAt - 1])) != 0)
            --insertAt;
        // A closing brace that shares its line with the last member moves to a line of its own.
        auto replaceEnd = insertAt;
        if (source.find('\n', insertAt) >= objectEnd) {
            insertion += lineBreak + baseIndent;
            replaceEnd = objectEnd;
        }
        if (members.empty()) {
            edits.push_back({ insertAt, replaceEnd, std::move(insertion) });
        }
        else if (insertAt == afterLastMember) {
            edits.push_back({ afterLastMember, replaceEnd, "," + insertion });
        }
        else {
            edits.push_back({ insertAt, replaceEnd, std::move(insertion) });
            edits.push_back({ afterLastMember, afterLastMember, "," });
        }
    }

    std::sort(edits.begin(), edits.end(),
        [](const TextEdit& left, const TextEdit& right) { return left.start > right.start; });
    result = source;
    for (const auto& edit : edits) result.replace(edit.start, edit.end - edit.start, edit.text);
    return true;
}

bool patchJsonObject(const std::string& source, const rapidjson::Value& patch, std::string& result)
{
    const std::string lineBreak = source.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    return patchObjectText(source, patch, {}, lineBreak, result);
}

std::string withTrailingNewline(std::string text)
{
    if (!text.empty() && text.back() == '\n') return text;
    return text + (text.find("\r\n") != std::string::npos ? "\r\n" : "\n");
}

std::optional<std::array<unsigned, 3>> configVersionParts(std::string_view text)
{
    std::array<unsigned, 3> parts{};
    for (size_t i = 0; i < parts.size(); ++i) {
        const auto dot = text.find('.');
        const auto part = text.substr(0, dot);
        if (part.empty() || (part.size() > 1 && part.front() == '0') ||
            (dot == text.npos) != (i == parts.size() - 1)) return std::nullopt;
        const auto end = part.data() + part.size();
        const auto [ptr, ec] = std::from_chars(part.data(), end, parts[i]);
        if (ec != std::errc{} || ptr != end) return std::nullopt;
        if (dot != text.npos) text.remove_prefix(dot + 1);
    }
    return parts;
}

bool uniqueKeys(const rapidjson::Value& value)
{
    if (value.IsArray()) {
        for (const auto& item : value.GetArray()) if (!uniqueKeys(item)) return false;
    }
    if (!value.IsObject()) return true;
    std::set<std::string_view> names;
    for (auto it = value.MemberBegin(); it != value.MemberEnd(); ++it) {
        if (!names.emplace(it->name.GetString(), it->name.GetStringLength()).second ||
            !uniqueKeys(it->value)) return false;
    }
    return true;
}

bool mergeMissingSettings(rapidjson::Value& installed, const rapidjson::Value& defaults,
    rapidjson::Value& patch, rapidjson::Document::AllocatorType& allocator,
    const std::string& prefix, std::string& error)
{
    for (auto field = defaults.MemberBegin(); field != defaults.MemberEnd(); ++field) {
        const auto& member = *field;
        const auto it = installed.FindMember(member.name);
        const auto key = prefix + member.name.GetString();
        rapidjson::Value addition;
        if (it == installed.MemberEnd()) {
            const auto* value = &member.value;
            if (key == "UseAsyncMetadataReads" && installed.HasMember("UseAsyncFFmpegCalls")) {
                value = &installed["UseAsyncFFmpegCalls"];
                if (!value->IsBool()) {
                    error = "Cannot migrate non-boolean UseAsyncFFmpegCalls.";
                    return false;
                }
            }
            addition.CopyFrom(*value, allocator);
            installed.AddMember(rapidjson::Value(member.name, allocator), rapidjson::Value(addition, allocator), allocator);
        } else {
            auto& value = it->value;
            // Config 1.13.0 turns the archive switch into a format; false/true keep their meaning.
            if (key == "Scan.ScanFlacMetadataArchives" && value.IsBool() && member.value.IsString()) {
                const char* format = value.GetBool() ? "binary" : "none";
                value.SetString(format, allocator);
                addition.SetString(format, allocator);
                patch.AddMember(rapidjson::Value(member.name, allocator), addition, allocator);
                continue;
            }
            if ((value.GetType() != member.value.GetType() && !(value.IsBool() && member.value.IsBool())) ||
                (member.value.IsInt() && !value.IsInt() && key != "JsonBatchTargetBytes") ||
                (key == "JsonBatchTargetBytes" && !value.IsUint64())) {
                error = "Incompatible configuration type for " + key + ".";
                return false;
            }
            // A user's preset set is replaced as a whole, never topped up with the default presets.
            if (!value.IsObject() || member.name == "Presets") continue;
            addition.SetObject();
            if (!mergeMissingSettings(value, member.value, addition, allocator, key + ".", error)) return false;
            if (addition.ObjectEmpty()) continue;
        }
        patch.AddMember(rapidjson::Value(member.name, allocator), addition, allocator);
    }
    return true;
}

bool validateConfigurationText(const std::string& content, AppSettingsJson& settings, std::string& error)
{
    if (!settings.loadFromJsonText(content)) {
        error = "Configuration is invalid; correct the field values and try again.";
        return false;
    }
    if (settings.LogLevel < 0 || settings.LogLevel > 6) {
        error = "LogLevel must be an integer from 0 through 6.";
        return false;
    }
    if (settings.AlbumsSplitThreshold <= 0) {
        error = "AlbumsSplitThreshold must be greater than zero.";
        return false;
    }
    return true;
}

std::string configRevisionFor(const std::string& content)
{
    std::uint64_t hash = 14695981039346656037ull;
    for (const unsigned char byte : content) {
        hash ^= byte;
        hash *= 1099511628211ull;
    }
    std::ostringstream stream;
    stream << std::hex << hash;
    return stream.str();
}

bool readConfigText(const fs::path& path, bool& exists, std::string& content, std::string& error)
{
    std::error_code ec;
    exists = fs::exists(pathForInspection(path), ec);
    if (ec) {
        error = "Cannot inspect configuration file: " + ec.message();
        return false;
    }
    if (!exists) return true;
    if (!fs::is_regular_file(pathForInspection(path), ec) || ec) {
        error = "Configuration path is not a readable regular file.";
        return false;
    }
    std::ifstream input(pathForInspection(path), std::ios::binary);
    if (!input) {
        error = "Configuration file cannot be opened for reading.";
        return false;
    }
    content.assign(std::istreambuf_iterator<char>(input), {});
    if (input.bad()) {
        error = "Configuration file could not be read completely.";
        return false;
    }
    if (content.starts_with("\xEF\xBB\xBF")) content.erase(0, 3);
    return true;
}

std::string snapshotJson(const fs::path& path, bool exists, const std::string& revision,
    const AppSettingsJson& settings)
{
    rapidjson::Document configuration;
    const auto json = settings.toJsonString();
    configuration.Parse(json.c_str(), json.size());
    rapidjson::StringBuffer buffer;
    rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
    writer.StartObject();
    writer.Key("schemaVersion"); writer.Int(1);
    const auto utf8Path = CommonUtils::path_to_utf8(path);
    writer.Key("path"); writer.String(utf8Path.data(), static_cast<rapidjson::SizeType>(utf8Path.size()));
    writer.Key("exists"); writer.Bool(exists);
    writer.Key("revision"); writer.String(revision.data(), static_cast<rapidjson::SizeType>(revision.size()));
    writer.Key("configuration"); configuration.Accept(writer);
    writer.EndObject();
    return buffer.GetString();
}

bool saveConfigText(const fs::path& path, const std::string& content,
    const std::string& expectedRevision, std::string& error)
{
    std::error_code ec;
    fs::create_directories(pathForInspection(path).parent_path(), ec);
    if (ec) {
        error = "Cannot create configuration directory: " + ec.message();
        return false;
    }
    auto lockPath = path;
    lockPath += ".lock";
    if (!fs::create_directory(pathForInspection(lockPath), ec)) {
        error = ec ? "Cannot acquire configuration save lock: " + ec.message()
            : "Configuration is being edited by another process; retry after it completes.";
        return false;
    }
    struct LockCleanup {
        fs::path path;
        ~LockCleanup()
        {
            std::error_code ignored;
            fs::remove(pathForInspection(path / "candidate.json"), ignored);
            fs::remove(pathForInspection(path), ignored);
        }
    } lockCleanup{ lockPath };

    bool currentExists = false;
    std::string currentContent;
    if (!readConfigText(path, currentExists, currentContent, error)) return false;
    const auto currentRevision = currentExists ? configRevisionFor(currentContent) : "missing";
    if (currentRevision != expectedRevision) {
        error = "Configuration changed before the save could be committed. Reload it before applying edits.";
        return false;
    }
    const auto temporary = lockPath / "candidate.json";
    auto backup = path;
    backup += ".bak";
    const auto backupFile = pathForInspection(backup);
    if (currentExists && fs::exists(fs::symlink_status(backupFile)) &&
        (!fs::is_regular_file(backupFile) || PlatformUtils::IsLinkOrReparsePoint(backup) ||
            fs::hard_link_count(backupFile) != 1)) {
        error = "Cannot replace a linked or non-regular configuration backup.";
        return false;
    }
    if (!PlatformUtils::WriteNewTextFile(temporary, content, ec)) {
        error = "Cannot create temporary configuration: " + ec.message();
        return false;
    }
    if (currentExists) {
        fs::copy_file(pathForInspection(path), pathForInspection(backup),
            fs::copy_options::overwrite_existing, ec);
        if (ec) {
            error = "Cannot create configuration backup: " + ec.message();
            fs::remove(pathForInspection(temporary), ec);
            return false;
        }
    }
#ifdef _WIN32
    if (!MoveFileExW(PlatformUtils::WindowsLongPath(temporary).c_str(),
            PlatformUtils::WindowsLongPath(path).c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        error = "Cannot atomically replace configuration: " +
            std::error_code(static_cast<int>(GetLastError()), std::system_category()).message();
        fs::remove(pathForInspection(temporary), ec);
        return false;
    }
#else
    fs::rename(pathForInspection(temporary), pathForInspection(path), ec);
    if (ec) {
        error = "Cannot atomically replace configuration: " + ec.message();
        fs::remove(pathForInspection(temporary), ec);
        return false;
    }
#endif
    return true;
}

std::string createGuid()
{
    std::array<unsigned char, 16> bytes{};
    std::random_device entropy;
    for (auto& byte : bytes) byte = static_cast<unsigned char>(entropy());
    bytes[6] = static_cast<unsigned char>((bytes[6] & 0x0F) | 0x40);
    bytes[8] = static_cast<unsigned char>((bytes[8] & 0x3F) | 0x80);
    std::ostringstream result;
    result << std::hex << std::setfill('0');
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        if (index == 4 || index == 6 || index == 8 || index == 10) result << '-';
        result << std::setw(2) << static_cast<unsigned int>(bytes[index]);
    }
    return result.str();
}

// Fills the setup answers into the template so its comments and layout are preserved.
std::optional<std::string> fillConfigTemplate(const std::string& templateText,
    const std::string& outputPath, const std::string& inputPath)
{
    rapidjson::StringBuffer outBuffer;
    rapidjson::Writer<rapidjson::StringBuffer> outWriter(outBuffer);
    outWriter.String(outputPath.c_str(), static_cast<rapidjson::SizeType>(outputPath.size()));

    rapidjson::StringBuffer listBuffer;
    rapidjson::Writer<rapidjson::StringBuffer> listWriter(listBuffer);
    listWriter.StartArray();
    listWriter.StartObject();
    listWriter.Key("isActive");
    listWriter.Bool(true);
    listWriter.Key("mediaPath");
    listWriter.String(inputPath.c_str(), static_cast<rapidjson::SizeType>(inputPath.size()));
    const auto libraryId = createGuid();
    listWriter.Key("LibraryId");
    listWriter.String(libraryId.c_str(), static_cast<rapidjson::SizeType>(libraryId.size()));
    listWriter.EndObject();
    listWriter.EndArray();

    auto text = replaceSingleMatch(templateText, outDirectoryPattern(),
        std::string("\"OutDirectory\": ") + outBuffer.GetString());
    if (text.empty()) return std::nullopt;
    text = replaceSingleMatch(text, mediaDirectoryListPattern(),
        std::string("\"MediaDirectoryList\": ") + listBuffer.GetString());
    if (text.empty()) return std::nullopt;

    auto check = AppSettingsJson::GetDefaultSettings();
    if (!check.loadFromJsonText(text) || check.OutDirectory != outputPath ||
        check.MediaDirectoryList.size() != 1 || !check.MediaDirectoryList[0].isActive ||
        check.MediaDirectoryList[0].mediaPath != inputPath) {
        return std::nullopt;
    }
    return text;
}
}

std::optional<fs::path> AppSettingsJson::FindDefaultConfigTemplate()
{
    const auto exeDir = PlatformUtils::ExecutableDirectory();
    if (exeDir.empty()) return std::nullopt;
    const fs::path candidates[] = {
        exeDir / DefaultConfigTemplateFileName,
        exeDir / ".." / "share" / "AudioLibraryToolkit" / DefaultConfigTemplateFileName,
    };
    for (const auto& candidate : candidates) {
        std::error_code ec;
        if (fs::is_regular_file(pathForInspection(candidate), ec) && !ec) {
            return candidate.lexically_normal();
        }
    }
    return std::nullopt;
}

fs::path userConfigPath(std::string& errorMessage) {
    try {
        return PlatformUtils::UserConfigDirectory() / AppSettingsJson::DefaultConfigFileName;
    }
    catch (const std::runtime_error& error) {
        errorMessage = error.what();
        return {};
    }
}

void save_string(const std::string& value, const fs::path& path) {
    std::ofstream out{ path, std::ios::binary };
    out << value;
}

std::string load_string(const fs::path& path) {
    std::ifstream in{ path, std::ios::binary };
    return std::string{ std::istreambuf_iterator<char>(in), {} };
}

std::shared_ptr<AppSettingsJson> AppSettingsJson::AppSetting() {
    if (AppSettingsInstance != nullptr) {
        return AppSettingsInstance;
    }

    std::string errorMessage;
    auto settings = LoadForCommandLine(std::nullopt, errorMessage);
    if (!settings) {
        std::cerr << "Error: " << errorMessage << std::endl;
        return nullptr;
    }
    const bool hasActiveLibrary = std::ranges::any_of(settings->MediaDirectoryList,
        [](const MediaDirectoryElement& library) { return library.isActive && !library.mediaPath.empty(); });
    if (settings->OutDirectory.empty() ||
        std::ranges::all_of(settings->OutDirectory, [](unsigned char ch) { return std::isspace(ch) != 0; }) ||
        !hasActiveLibrary) {
        AppSettingsInstance.reset();
        std::cerr << "Error: Edit the configuration file and set OutDirectory and at least one active "
            "MediaDirectoryList entry with a mediaPath before using the menu." << std::endl;
        return nullptr;
    }
    return settings;
}

bool AppSettingsJson::CreateInitialConfiguration(const fs::path& configPath,
    bool interactive, std::istream& input, std::ostream& output, std::string& errorMessage)
{
    return CreateInitialConfiguration(configPath, std::nullopt, interactive, input, output, errorMessage);
}

bool AppSettingsJson::CreateInitialConfiguration(const fs::path& configPath,
    const std::optional<fs::path>& templatePath,
    bool interactive, std::istream& input, std::ostream& output, std::string& errorMessage,
    bool allowIncomplete)
{
    std::optional<std::string> templateText;
    if (templatePath.has_value()) {
        std::string problem;
        templateText = readConfigTemplate(*templatePath, problem);
        if (!templateText) {
            output << "Warning: default configuration template '" << CommonUtils::path_to_utf8(*templatePath)
                << "' " << problem << "; using built-in defaults.\n";
        }
    }

    auto settings = GetDefaultSettings();
    bool completed = false;
    std::string outputPath;
    std::string inputPath;
    if (interactive) {
        output << "First-time setup. Enter an output directory and an existing audio library directory.\n"
            "The configuration can be opened and edited after setup.\n";
        const auto readPath = [&](const char* prompt, bool mustExist, std::string& result) {
            for (;;) {
                output << prompt << std::flush;
                std::string value;
                if (!PlatformUtils::ReadUtf8Line(input, value)) return false;
                if (value.empty() || std::ranges::all_of(value,
                        [](unsigned char ch) { return std::isspace(ch) != 0; })) {
                    output << "A path is required.\n";
                    continue;
                }
                std::error_code ec;
                auto path = fs::absolute(CommonUtils::path_from_utf8(value), ec).lexically_normal();
                if (ec) {
                    output << "Cannot resolve that path: " << ec.message() << '\n';
                    continue;
                }
                if (path.filename().empty() && path.has_relative_path()) {
                    path = path.parent_path();
                }
                const auto status = fs::status(pathForInspection(path), ec);
                if (ec && ec != std::errc::no_such_file_or_directory) {
                    output << "Cannot inspect that path: " << ec.message() << '\n';
                    continue;
                }
                if ((mustExist && !fs::is_directory(status)) ||
                    (!mustExist && fs::exists(status) && !fs::is_directory(status))) {
                    output << (mustExist ? "The input must be an existing directory.\n" :
                        "The output path must be a directory or a new directory path.\n");
                    continue;
                }
                result = CommonUtils::path_to_utf8(path);
                return true;
            }
        };
        completed = readPath("Output directory: ", false, outputPath) &&
            readPath("Input library directory: ", true, inputPath);
        if (completed) {
            settings.OutDirectory = outputPath;
            settings.MediaDirectoryList.push_back({ true, inputPath, std::nullopt, createGuid() });
        }
    }

    std::string content;
    if (templateText) {
        if (!completed) {
            content = *templateText;
        }
        else if (auto filled = fillConfigTemplate(*templateText, outputPath, inputPath)) {
            content = std::move(*filled);
        }
        else {
            output << "Warning: cannot fill the default configuration template; using built-in defaults.\n";
        }
    }
    if (content.empty()) {
        content = settings.toJsonString() + "\n";
    }

    std::error_code ec;
    fs::create_directories(pathForInspection(configPath).parent_path(), ec);
    if (ec) {
        errorMessage = "Cannot create configuration directory '" +
            CommonUtils::path_to_utf8(configPath.parent_path()) + "': " + ec.message();
        return false;
    }
    if (!PlatformUtils::WriteNewTextFile(configPath, content, ec)) {
        errorMessage = "Cannot create configuration file '" + CommonUtils::path_to_utf8(configPath) +
            "': " + ec.message() + ". Existing files are not overwritten; check for an incomplete file.";
        return false;
    }
    if (!completed && !allowIncomplete) {
        errorMessage = "Initial configuration created at '" + CommonUtils::path_to_utf8(configPath) +
            "'. Open and edit it to set OutDirectory and at least one active MediaDirectoryList "
            "entry with a mediaPath, then run the application again.";
        return false;
    }
    output << (completed ? "Configuration saved. You can open and edit it at "
        : "Default configuration created. You can open and edit it at ")
        << CommonUtils::path_to_utf8(configPath) << ".\n";
    return true;
}

bool AppSettingsJson::CreateDefaultConfiguration(const fs::path& configPath, std::string& errorMessage)
{
    std::istringstream input;
    std::ostringstream output;
    return CreateInitialConfiguration(configPath, FindDefaultConfigTemplate(), false,
        input, output, errorMessage, true);
}

std::shared_ptr<AppSettingsJson> AppSettingsJson::LoadForCommandLine(
    const std::optional<fs::path>& explicitConfigPath,
    std::string& errorMessage)
{
    fs::path configPath;
    if (explicitConfigPath.has_value()) {
        configPath = explicitConfigPath.value();
        std::error_code ec;
        if (!fs::is_regular_file(pathForInspection(configPath), ec) || ec) {
            errorMessage = "Specified configuration file is not readable: " + CommonUtils::path_to_utf8(configPath);
            return nullptr;
        }
    }
    else {
        configPath = userConfigPath(errorMessage);
        if (configPath.empty()) {
            return nullptr;
        }
        const auto prototypeConfigPath = configPath.parent_path().parent_path() /
            DefaultConfigFileName;
        std::error_code prototypeError;
        const bool prototypeExists = fs::exists(pathForInspection(prototypeConfigPath), prototypeError);
        if (prototypeError) {
            errorMessage = "Cannot inspect prototype configuration file '" +
                CommonUtils::path_to_utf8(prototypeConfigPath) + "': " + prototypeError.message();
            return nullptr;
        }
        if (prototypeExists &&
            fs::is_regular_file(pathForInspection(prototypeConfigPath), prototypeError) &&
            !prototypeError) {
            std::cerr << "Notice: an unversioned prototype configuration was found at '"
                << CommonUtils::path_to_utf8(prototypeConfigPath)
                << "'. It is not read, changed, or migrated. The current configuration is '"
                << CommonUtils::path_to_utf8(configPath) << "'.\n";
        }
        else if (prototypeError) {
            errorMessage = "Cannot inspect prototype configuration file '" +
                CommonUtils::path_to_utf8(prototypeConfigPath) + "': " + prototypeError.message();
            return nullptr;
        }
        std::error_code ec;
        const bool exists = fs::exists(pathForInspection(configPath), ec);
        if (ec) {
            errorMessage = "Cannot inspect configuration file '" +
                CommonUtils::path_to_utf8(configPath) + "': " + ec.message();
            return nullptr;
        }
        if (!exists) {
            const bool interactive = PlatformUtils::IsStdinInteractive() && PlatformUtils::IsStdoutInteractive();
            if (!CreateInitialConfiguration(configPath, FindDefaultConfigTemplate(), interactive,
                    std::cin, std::cout, errorMessage)) {
                return nullptr;
            }
        }
        else if (!fs::is_regular_file(pathForInspection(configPath), ec) || ec) {
            errorMessage = "Configuration path is not a readable regular file: " +
                CommonUtils::path_to_utf8(configPath);
            return nullptr;
        }
    }

    auto settings = LoadWithDefaults(configPath, errorMessage);
    if (settings) {
        AppSettingsInstance = settings;
    }
    return settings;
}

// Built-in defaults are overlaid by the configuration file, if any.
// Shared by the command line and the interactive menu so both resolve settings identically.
std::shared_ptr<AppSettingsJson> AppSettingsJson::LoadWithDefaults(
    const fs::path& configPath, std::string& errorMessage)
{
    auto settings = std::make_shared<AppSettingsJson>(GetDefaultSettings());
    if (!configPath.empty() && !settings->loadFromFile(configPath)) {
        errorMessage = "Failed to load configuration file: " + CommonUtils::path_to_utf8(configPath);
        return nullptr;
    }

    if (settings->LogLevel < 0 || settings->LogLevel > 6) {
        errorMessage = "LogLevel must be an integer from 0 through 6.";
        return nullptr;
    }
    if (settings->AlbumsSplitThreshold <= 0) {
        errorMessage = "AlbumsSplitThreshold must be greater than zero.";
        return nullptr;
    }
    return settings;
}

fs::path AppSettingsJson::ResolveConfigPath(
    const std::optional<fs::path>& explicitConfigPath, std::string& errorMessage)
{
    fs::path path;
    if (explicitConfigPath) {
        path = *explicitConfigPath;
    }
    else {
        path = userConfigPath(errorMessage);
        if (path.empty()) return {};
    }
    std::error_code ec;
    path = fs::absolute(path, ec).lexically_normal();
    if (ec) {
        errorMessage = "Cannot resolve configuration path: " + ec.message();
        return {};
    }
    return path;
}

bool AppSettingsJson::ReadConfigurationSnapshot(
    const std::optional<fs::path>& explicitConfigPath, std::string& snapshot,
    std::string& errorMessage)
{
    const auto path = ResolveConfigPath(explicitConfigPath, errorMessage);
    if (path.empty()) return false;
    bool exists = false;
    std::string content;
    if (!readConfigText(path, exists, content, errorMessage)) return false;
    auto settings = GetDefaultSettings();
    if (exists && !validateConfigurationText(content, settings, errorMessage)) return false;
    const auto revision = exists ? configRevisionFor(content) : "missing";
    snapshot = snapshotJson(path, exists, revision, settings);
    return true;
}

bool AppSettingsJson::UpgradeConfiguration(const std::optional<fs::path>& explicitConfigPath,
    const std::optional<std::string>& expectedRevision, std::string& result, std::string& error)
{
    const auto path = ResolveConfigPath(explicitConfigPath, error);
    if (path.empty()) return false;
    bool exists = false;
    std::string original;
    if (!readConfigText(path, exists, original, error)) return false;
    if (!exists) {
        error = "No installed configuration at " + CommonUtils::path_to_utf8(path) +
            ". Create a default configuration first.";
        return false;
    }
    const auto revision = configRevisionFor(original);
    if (expectedRevision && *expectedRevision != revision) {
        error = "Configuration changed since the upgrade check. Reload it and check again.";
        return false;
    }
    const auto templatePath = FindDefaultConfigTemplate();
    if (!templatePath) {
        error = "The installed config.default.json is missing. Reinstall the toolkit.";
        return false;
    }
    auto text = readConfigTemplate(*templatePath, error);
    if (!text) {
        error = "Installed config.default.json " + error + ".";
        return false;
    }
    rapidjson::Document defaults, builtin, installed;
    defaults.Parse<rapidjson::kParseCommentsFlag>(text->data(), text->size());
    builtin.Parse(GetDefaultSettings().toJsonString().c_str());
    if (text->find('\0') != std::string::npos || defaults.HasParseError() || !uniqueKeys(defaults) || defaults != builtin) {
        error = "Installed template does not match this toolkit's configuration defaults. Reinstall it.";
        return false;
    }
    installed.Parse<rapidjson::kParseCommentsFlag>(original.data(), original.size());
    if (original.find('\0') != std::string::npos || installed.HasParseError() ||
        !installed.IsObject() || !uniqueKeys(installed)) {
        error = "Installed configuration must be a JSONC object with unique keys.";
        return false;
    }
    const bool versioned = installed.HasMember("Version");
    if (versioned && !installed["Version"].IsString()) {
        error = "Installed Version must be a string.";
        return false;
    }
    const std::string version = versioned
        ? std::string(installed["Version"].GetString(), installed["Version"].GetStringLength()) : "unversioned";
    const auto sourceVersion = configVersionParts(version);
    const auto targetVersion = configVersionParts(ConfigVersion);
    if (!targetVersion || (versioned && (!sourceVersion || sourceVersion->front() != targetVersion->front() ||
            *sourceVersion > *targetVersion))) {
        error = "Unsupported installed configuration version " + version + "; refusing to overwrite or downgrade.";
        return false;
    }
    bool layoutChanged = installed.HasMember("ExtraAudioQualityMetrics");
    for (const auto& field : configFieldGroups) layoutChanged |= installed.HasMember(field.field);
    std::string migrationBase = original;
    if (layoutChanged) {
        if (!regroupConfigurationText(original, migrationBase)) {
            error = "Cannot safely regroup the legacy configuration.";
            return false;
        }
        installed.Parse<rapidjson::kParseCommentsFlag>(migrationBase.data(), migrationBase.size());
        if (installed.HasParseError() || !installed.IsObject() || !uniqueKeys(installed)) {
            error = "Regrouped configuration is invalid; nothing was saved.";
            return false;
        }
    }
    // The legacy executable selection is an effective value, not a new default to overwrite.
    if (installed.HasMember("FLACSettings") && installed["FLACSettings"].IsObject() &&
        installed["FLACSettings"].HasMember("ffmpeg_exe_name")) {
        auto& alloc = installed.GetAllocator();
        if (!installed.HasMember("Tools"))
            installed.AddMember("Tools", rapidjson::Value(rapidjson::kObjectType), alloc);
        if (!installed["Tools"].IsObject()) {
            error = "Tools must be an object.";
            return false;
        }
        if (!installed["Tools"].HasMember("FFmpeg"))
            installed["Tools"].AddMember("FFmpeg", rapidjson::Value(rapidjson::kObjectType), alloc);
        if (!installed["Tools"]["FFmpeg"].IsObject()) {
            error = "Tools.FFmpeg must be an object.";
            return false;
        }
        if (!installed["Tools"]["FFmpeg"].HasMember("Executable")) {
            rapidjson::Document aliasPatch(rapidjson::kObjectType);
            aliasPatch.CopyFrom(installed["Tools"], aliasPatch.GetAllocator());
            aliasPatch["FFmpeg"].AddMember("Executable",
                rapidjson::Value(installed["FLACSettings"]["ffmpeg_exe_name"], aliasPatch.GetAllocator()),
                aliasPatch.GetAllocator());
            rapidjson::Document rootPatch(rapidjson::kObjectType);
            rootPatch.AddMember("Tools", rapidjson::Value(aliasPatch, rootPatch.GetAllocator()), rootPatch.GetAllocator());
            std::string aliased;
            if (!patchJsonObject(migrationBase, rootPatch, aliased)) {
                error = "Cannot migrate the legacy encoder selection.";
                return false;
            }
            migrationBase = std::move(aliased);
            installed.Parse<rapidjson::kParseCommentsFlag>(migrationBase.data(), migrationBase.size());
            layoutChanged = true;
        }
    }
    std::string withLibraryIds;
    bool libraryIdsAdded = false;
    if (!addMissingLibraryIds(migrationBase, withLibraryIds, libraryIdsAdded)) {
        error = "Cannot safely add stable IDs to legacy library entries.";
        return false;
    }
    if (libraryIdsAdded) {
        migrationBase = std::move(withLibraryIds);
        installed.Parse<rapidjson::kParseCommentsFlag>(migrationBase.data(), migrationBase.size());
        if (installed.HasParseError() || !installed.IsObject() || !uniqueKeys(installed)) {
            error = "Configuration with stable library IDs is invalid; nothing was saved.";
            return false;
        }
        layoutChanged = true;
    }
    rapidjson::Document patch(rapidjson::kObjectType);
    auto& allocator = installed.GetAllocator();
    if (!mergeMissingSettings(installed, defaults, patch, allocator, "", error)) return false;
    if (versioned && version != ConfigVersion) {
        patch.AddMember("Version", rapidjson::StringRef(ConfigVersion), allocator);
        installed["Version"].SetString(rapidjson::StringRef(ConfigVersion));
    }
    std::string candidate;
    if (!patchJsonObject(migrationBase, patch, candidate)) {
        error = "Cannot safely merge the template into this configuration.";
        return false;
    }
    rapidjson::Document merged;
    merged.Parse<rapidjson::kParseCommentsFlag>(candidate.data(), candidate.size());
    if (merged.HasParseError() || merged != installed) {
        error = "Merged file does not contain the expected configuration; nothing was saved.";
        return false;
    }
    auto settings = GetDefaultSettings();
    if (!validateConfigurationText(candidate, settings, error)) return false;
    if (!expectedRevision) {
        rapidjson::Document status(rapidjson::kObjectType);
        auto& alloc = status.GetAllocator();
        status.AddMember("path", rapidjson::Value(CommonUtils::path_to_utf8(path).c_str(), alloc), alloc);
        status.AddMember("revision", rapidjson::Value(revision.c_str(), alloc), alloc);
        status.AddMember("installedVersion", rapidjson::Value(version.c_str(), alloc), alloc);
        status.AddMember("targetVersion", rapidjson::StringRef(ConfigVersion), alloc);
        status.AddMember("needsMigration", layoutChanged || !patch.ObjectEmpty(), alloc);
        result = serializeJsonValue(status);
        return true;
    }
    if (layoutChanged || !patch.ObjectEmpty()) {
        const auto target = fs::canonical(pathForInspection(path));
        if (PlatformUtils::IsLinkOrReparsePoint(path) || fs::equivalent(target, pathForInspection(*templatePath))) {
            error = "Cannot migrate a linked config or the shipped template itself.";
            return false;
        }
        for (const auto& media : settings.MediaDirectoryList) {
            if (media.mediaPath.empty()) continue;
            const auto library = fs::weakly_canonical(pathForInspection(fs::absolute(CommonUtils::path_from_utf8(media.mediaPath))));
            if (DuplicateReview::IsSameOrChildPath(target, library)) {
                error = "Cannot write a config or backup inside a configured source library.";
                return false;
            }
        }
        if (!saveConfigText(path, candidate, revision, error)) return false;
    }
    result = snapshotJson(path, true, configRevisionFor(candidate), settings);
    return true;
}

bool AppSettingsJson::ApplyConfigurationPatch(
    const std::optional<fs::path>& explicitConfigPath, const std::string& expectedRevision,
    const std::string& patchJson, bool persist, std::string& snapshot, std::string& errorMessage)
{
    const auto path = ResolveConfigPath(explicitConfigPath, errorMessage);
    if (path.empty()) return false;
    bool exists = false;
    std::string original;
    if (!readConfigText(path, exists, original, errorMessage)) return false;
    const auto currentRevision = exists ? configRevisionFor(original) : "missing";
    if (expectedRevision != currentRevision) {
        errorMessage = "Configuration changed since it was loaded. Reload it before applying edits.";
        return false;
    }

    rapidjson::Document patchDocument;
    patchDocument.Parse<rapidjson::kParseCommentsFlag>(patchJson.c_str(), patchJson.size());
    if (patchDocument.HasParseError() || !patchDocument.IsObject()) {
        errorMessage = "Configuration patch must be a valid JSON object.";
        return false;
    }
    const auto base = exists ? original : GetDefaultSettings().toJsonString();
    if (patchDocument.HasMember("Version")) {
        // Older clients may echo unchanged fields; only migration may advance the stored Version.
        rapidjson::Document saved;
        saved.Parse<rapidjson::kParseCommentsFlag>(base.data(), base.size());
        if (saved.HasParseError() || !saved.IsObject() || !saved.HasMember("Version") ||
            saved["Version"] != patchDocument["Version"]) {
            errorMessage = "Version is managed by configuration migration, not a settings patch.";
            return false;
        }
    }
    std::set<std::string> patchKeys;
    for (auto member = patchDocument.MemberBegin(); member != patchDocument.MemberEnd(); ++member) {
        if (!patchKeys.emplace(member->name.GetString(), member->name.GetStringLength()).second) {
            errorMessage = "Configuration patch contains a duplicate setting key.";
            return false;
        }
    }
    if (patchKeys.empty()) {
        errorMessage = "Configuration patch contains no settings.";
        return false;
    }
    rapidjson::Document baseDocument;
    baseDocument.Parse<rapidjson::kParseCommentsFlag>(base.data(), base.size());
    if (baseDocument.HasParseError() || !baseDocument.IsObject()) {
        errorMessage = "The existing configuration is invalid; correct it before editing.";
        return false;
    }
    for (const auto& field : configFieldGroups) {
        if (!baseDocument.HasMember(field.group) || !patchDocument.HasMember(field.field)) continue;
        auto& allocator = patchDocument.GetAllocator();
        if (!patchDocument.HasMember(field.group))
            patchDocument.AddMember(rapidjson::Value(field.group, allocator),
                rapidjson::Value(rapidjson::kObjectType), allocator);
        if (!patchDocument[field.group].IsObject() || patchDocument[field.group].HasMember(field.field)) {
            errorMessage = "A setting patch cannot specify both a grouped and legacy value.";
            return false;
        }
        rapidjson::Value value(patchDocument[field.field], allocator);
        patchDocument[field.group].AddMember(rapidjson::Value(field.field, allocator), value, allocator);
        patchDocument.RemoveMember(field.field);
    }

    std::string candidate;
    if (!patchJsonObject(base, patchDocument, candidate)) {
        errorMessage = "Configuration could not be safely updated; the original file was not changed.";
        return false;
    }
    candidate = withTrailingNewline(std::move(candidate));
    auto settings = GetDefaultSettings();
    if (!validateConfigurationText(candidate, settings, errorMessage)) return false;
    if (persist) {
        if (!saveConfigText(path, candidate, currentRevision, errorMessage)) return false;
        snapshot = snapshotJson(path, true, configRevisionFor(candidate), settings);
    }
    else {
        snapshot = snapshotJson(path, exists, currentRevision, settings);
    }
    return true;
}

// Convert UTF-8 string to wide string
std::wstring UTF8ToWide(const std::string& str) {
    return CommonUtils::path_from_utf8(str).wstring();
}

namespace {
// Config files tolerate unknown keys; a session override must not silently ignore a mistyped setting name.
bool findUnknownFlacKey(const rapidjson::Value& overrides, const rapidjson::Value& known, const std::string& path,
    std::string& unknown)
{
    for (auto member = overrides.MemberBegin(); member != overrides.MemberEnd(); ++member) {
        const std::string name(member->name.GetString(), member->name.GetStringLength());
        const auto reference = known.FindMember(member->name);
        if (reference == known.MemberEnd()) {
            unknown = path + name;
            return true;
        }
        if (name != "ExtraEncoderOptions" && member->value.IsObject() && reference->value.IsObject() &&
            findUnknownFlacKey(member->value, reference->value, path + name + ".", unknown)) return true;
    }
    return false;
}
}

bool AppSettingsJson::ApplyFlacOverrides(const std::string& overridesJson, FlacFormatSettings& flac,
    std::string& errorMessage)
{
    rapidjson::Document overrides;
    overrides.Parse(overridesJson.c_str());
    if (overrides.HasParseError() || !overrides.IsObject()) {
        errorMessage = "FLAC overrides must be a JSON object.";
        return false;
    }
    rapidjson::Document wrapper;
    wrapper.SetObject();
    auto& allocator = wrapper.GetAllocator();
    const auto known = flacJson(FlacFormatSettings{}, allocator);
    std::string unknown;
    if (findUnknownFlacKey(overrides, known, "", unknown)) {
        errorMessage = "Invalid FLAC override: unknown setting " + unknown + ".";
        return false;
    }
    rapidjson::Value copy(overrides, allocator);
    wrapper.AddMember("Flac", copy, allocator);
    FFmpegToolSettings candidate;
    candidate.Flac = flac;
    std::string detail;
    if (!readFFmpegSettings(wrapper, candidate, &detail)) {
        errorMessage = "Invalid FLAC override: " + detail;
        return false;
    }
    flac = std::move(candidate.Flac);
    return true;
}

// Convert object to JSON string
std::string AppSettingsJson::toJsonString() const {
    rapidjson::Document doc;
    doc.SetObject();
    auto& allocator = doc.GetAllocator();

    doc.AddMember("Version", rapidjson::Value(Version.c_str(), allocator), allocator);
    doc.AddMember("OutDirectory", rapidjson::Value(OutDirectory.c_str(), allocator), allocator);
    auto tools = FFmpeg;
    if (tools.Executable == L"bundled" && FLACSettings.ffmpeg_exe_name != L"bundled")
        tools.Executable = FLACSettings.ffmpeg_exe_name;
    doc.AddMember("FFmpeg", ffmpegJson(tools, allocator), allocator);

    rapidjson::Value mediaArray(rapidjson::kArrayType);
    for (const auto& media : MediaDirectoryList) {
        rapidjson::Value mediaObj(rapidjson::kObjectType);
        mediaObj.AddMember("isActive", media.isActive, allocator);
        mediaObj.AddMember("mediaPath", rapidjson::Value(media.mediaPath.c_str(), allocator), allocator);
        mediaObj.AddMember("LibraryId",
            rapidjson::Value(media.libraryId.c_str(), allocator), allocator);
		if (media.mediaName.has_value()) {
			std::string mediaName = media.mediaName.value();
			mediaObj.AddMember("mediaName", rapidjson::Value(mediaName.c_str(), allocator), allocator);
		}
		else {
			mediaObj.AddMember("mediaName", rapidjson::Value().SetNull(), allocator);
		}
        mediaArray.PushBack(mediaObj, allocator);
    }
    doc.AddMember("MediaDirectoryList", mediaArray, allocator);

    const auto policyName = [](MetadataSidecarPolicy policy) {
        return policy == MetadataSidecarPolicy::Disabled ? "disabled" :
            policy == MetadataSidecarPolicy::Optional ? "optional" : "required";
    };
    rapidjson::Value sidecarObj(rapidjson::kObjectType);
    sidecarObj.AddMember("Format", rapidjson::StringRef(
        MetadataSidecars.Format == MetadataSidecarFormat::Both ? "both" :
        MetadataSidecars.Format == MetadataSidecarFormat::Json ? "json" : "binary"), allocator);
    sidecarObj.AddMember("ConvertToFlac", rapidjson::StringRef(policyName(MetadataSidecars.ConvertToFlac)), allocator);
    sidecarObj.AddMember("ConvertToMp3", rapidjson::StringRef(policyName(MetadataSidecars.ConvertToMp3)), allocator);
    sidecarObj.AddMember("ConvertToOpus", rapidjson::StringRef(policyName(MetadataSidecars.ConvertToOpus)), allocator);
    sidecarObj.AddMember("ConvertToAac", rapidjson::StringRef(policyName(MetadataSidecars.ConvertToAac)), allocator);
    doc.AddMember("MetadataSidecars", sidecarObj, allocator);

    rapidjson::Value repairObj(rapidjson::kObjectType);
    for (const auto& field : RepairCategoryOptions::Fields) {
        const auto mode = RepairIntegrity::ModeName(RepairCategories.*field.member);
        repairObj.AddMember(rapidjson::StringRef(field.key),
            rapidjson::StringRef(mode.data(), static_cast<rapidjson::SizeType>(mode.size())), allocator);
    }
    doc.AddMember("RepairCategories", repairObj, allocator);

    doc.AddMember("LogLevel", LogLevel, allocator);
    doc.AddMember("UseAsyncMetadataReads", UseAsyncMetadataReads, allocator);
    doc.AddMember("Incremental", Incremental, allocator);
    doc.AddMember("ScanFlacMetadataArchives",
        rapidjson::Value(MetadataSidecarFormatKey(ScanFlacMetadataArchives), allocator), allocator);
    doc.AddMember("ScanTier", rapidjson::Value(ScanTier.c_str(), allocator), allocator);
    rapidjson::Value catalog(rapidjson::kObjectType);
    catalog.AddMember("DatabasePath",
        rapidjson::Value(CatalogDatabasePath.c_str(), allocator), allocator);
    catalog.AddMember("StorageKind",
        rapidjson::Value(CatalogStorageKind.c_str(), allocator), allocator);
    doc.AddMember("Catalog", catalog, allocator);
    doc.AddMember("TagIssueResolution", rapidjson::Value(TagIssueResolution.c_str(), allocator), allocator);
    doc.AddMember("ParallelJobs", ParallelJobs, allocator);
    doc.AddMember("ContinueOnError", ContinueOnError, allocator);
    doc.AddMember("Playlists", Playlists, allocator);
    doc.AddMember("SplitCueSheets", SplitCueSheets, allocator);
    doc.AddMember("LossySources", rapidjson::Value(LossySources.c_str(), allocator), allocator);
    doc.AddMember("ReplayGain", rapidjson::Value(ReplayGain.c_str(), allocator), allocator);
    rapidjson::Value presetsObj(rapidjson::kObjectType);
    for (const auto& preset : Presets) {
        rapidjson::Value presetObj(rapidjson::kObjectType);
        presetObj.AddMember("Target", rapidjson::StringRef(AudioTargetKey(preset.Target)), allocator);
        if (preset.Mp3Quality) presetObj.AddMember("Mp3Quality", *preset.Mp3Quality, allocator);
        if (preset.BitrateKbps) presetObj.AddMember("BitrateKbps", *preset.BitrateKbps, allocator);
        if (preset.MaxArtworkSize) presetObj.AddMember("MaxArtworkSize", *preset.MaxArtworkSize, allocator);
        if (preset.DownmixToStereo) presetObj.AddMember("DownmixToStereo", *preset.DownmixToStereo, allocator);
        if (preset.ReplayGain) {
            presetObj.AddMember("ReplayGain", rapidjson::StringRef(ReplayGainModeName(*preset.ReplayGain)), allocator);
        }
        if (preset.LossySources) {
            presetObj.AddMember("LossySources",
                rapidjson::StringRef(LossySourcePolicyName(*preset.LossySources)), allocator);
        }
        presetsObj.AddMember(rapidjson::Value(preset.Name.c_str(), allocator), presetObj, allocator);
    }
    doc.AddMember("Presets", presetsObj, allocator);
    doc.AddMember("MetadataScanMaxThreads", MetadataScanMaxThreads, allocator);
    doc.AddMember("DecodeWorkers", DecodeWorkers, allocator);
    rapidjson::Value catalogExtensions(rapidjson::kArrayType);
    for (const auto& extension : CatalogExtensions) {
        rapidjson::Value value;
        value.SetString(extension.c_str(), static_cast<rapidjson::SizeType>(extension.size()), allocator);
        catalogExtensions.PushBack(value, allocator);
    }
    doc.AddMember("CatalogExtensions", catalogExtensions, allocator);
    doc.AddMember("MinMatchingTracksForDuplicate", MinMatchingTracksForDuplicate, allocator);
    doc.AddMember("SizeMatchPercentageThreshold", SizeMatchPercentageThreshold, allocator);
    doc.AddMember("RecursionDirectorySearchDepth", RecursionDirectorySearchDepth, allocator);
    doc.AddMember("AlbumsSplitThreshold", AlbumsSplitThreshold, allocator);
    doc.AddMember("JsonBatchTargetBytes", JsonBatchTargetBytes, allocator);
    doc.AddMember("DuplicateDurationToleranceSeconds", DuplicateDurationToleranceSeconds, allocator);
    doc.AddMember("DuplicateFuzzyNames", DuplicateFuzzyNames, allocator);
    doc.AddMember("DuplicateStripEditionText", DuplicateStripEditionText, allocator);
    doc.AddMember("DuplicatePartialMatches", DuplicatePartialMatches, allocator);
    doc.AddMember("DuplicatePartialMinCoverage", DuplicatePartialMinCoverage, allocator);

    groupConfiguration(doc);
    rapidjson::StringBuffer buffer;
    rapidjson::PrettyWriter<rapidjson::StringBuffer> writer(buffer);
    doc.Accept(writer);

    return buffer.GetString();
}

// Save JSON to a file
void AppSettingsJson::saveToFile(const std::filesystem::path& filename) const {
    std::ofstream ofs(pathForInspection(filename));
    if (!ofs) {
        std::cerr << "Error: Cannot open file for writing: " << filename << std::endl;
        return;
    }

    rapidjson::OStreamWrapper osw(ofs);
    rapidjson::PrettyWriter<rapidjson::OStreamWrapper> writer(osw);

    rapidjson::Document doc;
    doc.Parse(toJsonString().c_str());
    doc.Accept(writer);
}

// Load JSON from a file
bool AppSettingsJson::loadFromFile(const std::filesystem::path& filename) {
    std::ifstream ifs(pathForInspection(filename), std::ios::binary);
    if (!ifs) {
        std::cerr << "Error: Cannot open file for reading: " << filename << std::endl;
        return false;
    }
    const std::string text{ std::istreambuf_iterator<char>(ifs), {} };
    if (ifs.bad()) {
        std::cerr << "Error: Cannot read file: " << filename << std::endl;
        return false;
    }
    return loadFromJsonText(text);
}

bool AppSettingsJson::loadFromJsonText(const std::string& text) {
    rapidjson::Document doc;
    doc.Parse<rapidjson::kParseCommentsFlag>(text.c_str(), text.size());

    if (doc.HasParseError() || !doc.IsObject() || !uniqueKeys(doc)) {
        std::cerr << "Error: Configuration must be a valid JSON object." << std::endl;
        return false;
    }
    if (!flattenConfiguration(doc)) return false;
    if (doc.HasMember("Catalog")) {
        const auto& catalog = doc["Catalog"];
        if (!catalog.IsObject()) {
            spdlog::error("Catalog must be an object.");
            return false;
        }
        if (catalog.HasMember("DatabasePath")) {
            if (!catalog["DatabasePath"].IsString()) {
                spdlog::error("Catalog.DatabasePath must be a string.");
                return false;
            }
            CatalogDatabasePath = catalog["DatabasePath"].GetString();
        }
        if (catalog.HasMember("StorageKind")) {
            if (!catalog["StorageKind"].IsString() ||
                (std::string_view(catalog["StorageKind"].GetString()) != "auto" &&
                    std::string_view(catalog["StorageKind"].GetString()) != "network")) {
                spdlog::error("Catalog.StorageKind must be auto or network.");
                return false;
            }
            CatalogStorageKind = catalog["StorageKind"].GetString();
        }
    }
    if (doc.HasMember("RepairCategories")) {
        RepairCategoryOptions::Overrides overrides;
        std::string error;
        if (!overrides.Read(doc, "RepairCategories", error)) {
            spdlog::error("{}", error);
            return false;
        }
        const auto categories = overrides.Resolve(RepairCategories);
        try {
            RepairIntegrity::EffectiveRules(categories, {}, false);
        }
        catch (const std::invalid_argument& exception) {
            spdlog::error("Invalid RepairCategories: {}", exception.what());
            return false;
        }
        RepairCategories = categories;
    }
    if (doc.HasMember("AlbumsSplitThreshold") &&
        (!doc["AlbumsSplitThreshold"].IsInt() || doc["AlbumsSplitThreshold"].GetInt() <= 0)) {
        spdlog::error("AlbumsSplitThreshold must be a positive integer.");
        return false;
    }
    if (doc.HasMember("JsonBatchTargetBytes") && !doc["JsonBatchTargetBytes"].IsUint64()) {
        spdlog::error("JsonBatchTargetBytes must be a non-negative integer.");
        return false;
    }
    if (doc.HasMember("LogLevel") &&
        (!doc["LogLevel"].IsInt() || doc["LogLevel"].GetInt() < 0 ||
            doc["LogLevel"].GetInt() > 6)) {
        spdlog::error("LogLevel must be an integer from 0 through 6.");
        return false;
    }
    if (doc.HasMember("MediaDirectoryList") && !doc["MediaDirectoryList"].IsArray()) {
        spdlog::error("MediaDirectoryList must be an array.");
        return false;
    }
    if (doc.HasMember("OutDirectory") && !doc["OutDirectory"].IsString()) {
        spdlog::error("OutDirectory must be a string.");
        return false;
    }
    if (doc.HasMember("MetadataScanMaxThreads") &&
        (!doc["MetadataScanMaxThreads"].IsInt() || doc["MetadataScanMaxThreads"].GetInt() < 0)) {
        spdlog::error("MetadataScanMaxThreads must be a non-negative integer.");
        return false;
    }
    if (doc.HasMember("DecodeWorkers") &&
        (!doc["DecodeWorkers"].IsInt() || doc["DecodeWorkers"].GetInt() < 0)) {
        spdlog::error("DecodeWorkers must be a non-negative integer.");
        return false;
    }
    if (doc.HasMember("CatalogExtensions")) {
        const auto& extensions = doc["CatalogExtensions"];
        static const std::set<std::string> supportedExtensions{
            ".flac", ".mp3", ".m4a", ".mp4", ".ogg", ".oga", ".opus",
            ".wv", ".ape", ".wav", ".aif", ".aiff"
        };
        if (!extensions.IsArray() || extensions.Empty()) {
            spdlog::error("CatalogExtensions must be a non-empty array of supported extensions.");
            return false;
        }
        std::vector<std::string> parsedExtensions;
        std::set<std::string> seenExtensions;
        for (const auto& value : extensions.GetArray()) {
            if (!value.IsString()) {
                spdlog::error("CatalogExtensions entries must be strings.");
                return false;
            }
            std::string extension = value.GetString();
            std::ranges::transform(extension, extension.begin(), [](unsigned char character) {
                return static_cast<char>(std::tolower(character));
            });
            if (!supportedExtensions.contains(extension)) {
                spdlog::error("Unsupported CatalogExtensions entry '{}'.", extension);
                return false;
            }
            if (!seenExtensions.insert(extension).second) {
                spdlog::error("Duplicate CatalogExtensions entry '{}'.", extension);
                return false;
            }
            parsedExtensions.push_back(std::move(extension));
        }
        CatalogExtensions = std::move(parsedExtensions);
    }
    if (doc.HasMember("SizeMatchPercentageThreshold") &&
        (!doc["SizeMatchPercentageThreshold"].IsInt() || doc["SizeMatchPercentageThreshold"].GetInt() < 0)) {
        spdlog::error("SizeMatchPercentageThreshold must be a non-negative integer.");
        return false;
    }
    if (doc.HasMember("DuplicateDurationToleranceSeconds") &&
        (!doc["DuplicateDurationToleranceSeconds"].IsNumber() ||
            !(doc["DuplicateDurationToleranceSeconds"].GetDouble() >= 0.0))) {
        spdlog::error("DuplicateDurationToleranceSeconds must be a non-negative number.");
        return false;
    }
    for (const char* name : { "DuplicateFuzzyNames", "DuplicateStripEditionText", "DuplicatePartialMatches" }) {
        if (doc.HasMember(name) && !doc[name].IsBool()) {
            spdlog::error("{} must be a boolean.", name);
            return false;
        }
    }
    if (doc.HasMember("DuplicatePartialMinCoverage") &&
        (!doc["DuplicatePartialMinCoverage"].IsInt() || doc["DuplicatePartialMinCoverage"].GetInt() < 1 ||
            doc["DuplicatePartialMinCoverage"].GetInt() > 100)) {
        spdlog::error("DuplicatePartialMinCoverage must be an integer from 1 through 100.");
        return false;
    }
    if (doc.HasMember("ScanTier") &&
        (!doc["ScanTier"].IsString() ||
            (std::string_view(doc["ScanTier"].GetString()) != "catalog" &&
                std::string_view(doc["ScanTier"].GetString()) != "integrity" &&
                std::string_view(doc["ScanTier"].GetString()) != "analysis"))) {
        spdlog::error("ScanTier must be catalog, integrity, or analysis.");
        return false;
    }
    if (doc.HasMember("TagIssueResolution") &&
        (!doc["TagIssueResolution"].IsString() ||
            (std::string_view(doc["TagIssueResolution"].GetString()) != "ask" &&
                std::string_view(doc["TagIssueResolution"].GetString()) != "auto"))) {
        spdlog::error("TagIssueResolution must be ask or auto.");
        return false;
    }
    if (doc.HasMember("ParallelJobs") &&
        (!doc["ParallelJobs"].IsInt() || doc["ParallelJobs"].GetInt() < 0 || doc["ParallelJobs"].GetInt() > 16)) {
        spdlog::error("ParallelJobs must be an integer from 0 (automatic) to 16.");
        return false;
    }
    if (doc.HasMember("ContinueOnError") && !doc["ContinueOnError"].IsBool()) {
        spdlog::error("ContinueOnError must be true or false.");
        return false;
    }
    if (doc.HasMember("Playlists") && !doc["Playlists"].IsBool()) {
        spdlog::error("Playlists must be true or false.");
        return false;
    }
    if (doc.HasMember("SplitCueSheets") && !doc["SplitCueSheets"].IsBool()) {
        spdlog::error("SplitCueSheets must be true or false.");
        return false;
    }
    if (doc.HasMember("LossySources")) {
        LossySourcePolicy policy;
        if (!doc["LossySources"].IsString() || !ParseLossySourcePolicy(doc["LossySources"].GetString(), policy)) {
            spdlog::error("LossySources must be skip, copy or transcode.");
            return false;
        }
    }
    if (doc.HasMember("ReplayGain")) {
        ReplayGainMode mode;
        if (!doc["ReplayGain"].IsString() || !ParseReplayGainMode(doc["ReplayGain"].GetString(), mode)) {
            spdlog::error("ReplayGain must be off, track or album.");
            return false;
        }
    }
    if (doc.HasMember("UseFFmpegLibraryAPI")) {
        spdlog::warn("UseFFmpegLibraryAPI is deprecated and ignored; metadata re-probes always use FFmpeg libraries.");
    }

    if (doc.HasMember("Version") && doc["Version"].IsString()) {
        Version = doc["Version"].GetString();
    }
    if (doc.HasMember("OutDirectory") && doc["OutDirectory"].IsString()) {
        OutDirectory = doc["OutDirectory"].GetString();
    }
    if (doc.HasMember("DatabaseFileName") && doc["DatabaseFileName"].IsString()) {
        DatabaseFileName = doc["DatabaseFileName"].GetString();
    }

    if (doc.HasMember("FLACSettings") && !doc["FLACSettings"].IsObject()) {
        spdlog::error("FLACSettings must be an object.");
        return false;
    }
    if (doc.HasMember("FLACSettings")) {
        const auto& flacObj = doc["FLACSettings"];
        if (flacObj.HasMember("ffmpeg_exe_name")) {
            const auto& value = flacObj["ffmpeg_exe_name"];
            if (!value.IsString()) {
                spdlog::error("FLACSettings.ffmpeg_exe_name must be a string.");
                return false;
            }
            const auto selection = UTF8ToWide(std::string(value.GetString(), value.GetStringLength()));
            if (!FFmpegRuntime::IsValidSelection(selection)) {
                spdlog::error("FLACSettings.ffmpeg_exe_name must be bundled or an absolute executable path; PATH lookup is disabled.");
                return false;
            }
            FLACSettings.ffmpeg_exe_name = FFmpegRuntime::IsBundledSelection(selection) ? L"bundled" : selection;
        }
        FFmpeg.Executable = FLACSettings.ffmpeg_exe_name;
    }
    if (doc.HasMember("FFmpeg") && !readFFmpegSettings(doc["FFmpeg"], FFmpeg)) return false;
    FLACSettings.ffmpeg_exe_name = FFmpeg.Executable;

    if (doc.HasMember("Presets") && !readConversionPresets(doc["Presets"], Presets)) return false;

    if (doc.HasMember("MetadataSidecars")) {
        const auto& sidecarObj = doc["MetadataSidecars"];
        if (!sidecarObj.IsObject()) {
            std::cerr << "Error: MetadataSidecars must be a JSON object." << std::endl;
            return false;
        }
        if (sidecarObj.HasMember("Format")) {
            const auto& value = sidecarObj["Format"];
            const std::string text = value.IsString() ? value.GetString() : "";
            if (text == "binary") MetadataSidecars.Format = MetadataSidecarFormat::Binary;
            else if (text == "json") MetadataSidecars.Format = MetadataSidecarFormat::Json;
            else if (text == "both") MetadataSidecars.Format = MetadataSidecarFormat::Both;
            else {
                std::cerr << "Error: MetadataSidecars.Format must be \"binary\", \"json\" or \"both\"." << std::endl;
                return false;
            }
        }
        const auto readPolicy = [&](const char* key, MetadataSidecarPolicy& policy) {
            if (!sidecarObj.HasMember(key)) return true;
            const auto& value = sidecarObj[key];
            const std::string text = value.IsString() ? value.GetString() : "";
            if (text == "disabled") policy = MetadataSidecarPolicy::Disabled;
            else if (text == "optional") policy = MetadataSidecarPolicy::Optional;
            else if (text == "required") policy = MetadataSidecarPolicy::Required;
            else {
                std::cerr << "Error: MetadataSidecars." << key
                    << " must be \"disabled\", \"optional\" or \"required\"." << std::endl;
                return false;
            }
            return true;
        };
        if (!readPolicy("ConvertToFlac", MetadataSidecars.ConvertToFlac) ||
            !readPolicy("ConvertToMp3", MetadataSidecars.ConvertToMp3) ||
            !readPolicy("ConvertToOpus", MetadataSidecars.ConvertToOpus) ||
            !readPolicy("ConvertToAac", MetadataSidecars.ConvertToAac)) {
            return false;
        }
    }

    if (doc.HasMember("MediaDirectoryList") && doc["MediaDirectoryList"].IsArray()) {
        MediaDirectoryList.clear();
        std::set<std::string> libraryIds;
        for (const auto& mediaObj : doc["MediaDirectoryList"].GetArray()) {
            if (!mediaObj.IsObject()) {
                spdlog::error("MediaDirectoryList entries must be objects.");
                return false;
            }
            MediaDirectoryElement media{};
            if (mediaObj.HasMember("isActive")) {
                if (!mediaObj["isActive"].IsBool()) {
                    spdlog::error("MediaDirectoryList isActive must be a boolean.");
                    return false;
                }
                media.isActive = mediaObj["isActive"].GetBool();
            }
            if (mediaObj.HasMember("mediaPath")) {
                if (!mediaObj["mediaPath"].IsString()) {
                    spdlog::error("MediaDirectoryList mediaPath must be a string.");
                    return false;
                }
                media.mediaPath = mediaObj["mediaPath"].GetString();
            }
            if (!mediaObj.HasMember("LibraryId") || !mediaObj["LibraryId"].IsString()) {
                spdlog::error("MediaDirectoryList entries require a LibraryId GUID.");
                return false;
            }
            media.libraryId = mediaObj["LibraryId"].GetString();
            if (!isGuid(media.libraryId)) {
                spdlog::error("MediaDirectoryList LibraryId must be a GUID.");
                return false;
            }
            if (!libraryIds.insert(media.libraryId).second) {
                spdlog::error("MediaDirectoryList LibraryId values must be unique.");
                return false;
            }
            if (media.isActive && (media.mediaPath.empty() ||
                std::ranges::all_of(media.mediaPath, [](unsigned char ch) { return std::isspace(ch) != 0; }))) {
                // An empty path would resolve to the process working directory.
                spdlog::error("Active MediaDirectoryList entries require a non-empty mediaPath.");
                return false;
            }
            if (mediaObj.HasMember("mediaName") && mediaObj["mediaName"].IsString()) {
                media.mediaName = mediaObj["mediaName"].GetString();
            }
			else {
                try
                {
                    std::filesystem::path path = CommonUtils::path_from_utf8(media.mediaPath);
                    if (std::filesystem::is_regular_file(pathForInspection(path))) {
                        path = path.parent_path();
                    }
                    if (path.filename().empty() && path.has_relative_path()) {
                        path = path.lexically_normal().parent_path();
                    }
                    media.mediaName = CommonUtils::path_to_utf8(path.filename());
                }
                catch (const std::filesystem::filesystem_error& e)
                {
                    spdlog::error("Error getting media name: {}", e.what());
                    media.mediaName = std::nullopt;
                }
			}


            MediaDirectoryList.push_back(media);
        }
    }

    if (doc.HasMember("LogLevel") && doc["LogLevel"].IsInt()) {
        LogLevel = doc["LogLevel"].GetInt();
    }
    if (doc.HasMember("UseAsyncMetadataReads") && doc["UseAsyncMetadataReads"].IsBool()) {
        UseAsyncMetadataReads = doc["UseAsyncMetadataReads"].GetBool();
    }
    else if (!doc.HasMember("UseAsyncMetadataReads") &&
        doc.HasMember("UseAsyncFFmpegCalls") && doc["UseAsyncFFmpegCalls"].IsBool()) {
        UseAsyncMetadataReads = doc["UseAsyncFFmpegCalls"].GetBool();
    }
    if (doc.HasMember("Incremental")) {
        if (!doc["Incremental"].IsBool()) {
            spdlog::error("Incremental must be a boolean.");
            return false;
        }
        Incremental = doc["Incremental"].GetBool();
    }
    if (doc.HasMember("ScanFlacMetadataArchives")) {
        const auto& archive = doc["ScanFlacMetadataArchives"];
        if (archive.IsBool()) {
            ScanFlacMetadataArchives = archive.GetBool() ? MetadataSidecarFormat::Binary : MetadataSidecarFormat::None;
        }
        else if (!archive.IsString() || !ParseMetadataSidecarFormat(
                std::string_view(archive.GetString(), archive.GetStringLength()), ScanFlacMetadataArchives)) {
            spdlog::error("ScanFlacMetadataArchives must be none, binary, json or both.");
            return false;
        }
    }
    if (doc.HasMember("ScanTier")) {
        ScanTier = doc["ScanTier"].GetString();
    }
    if (doc.HasMember("TagIssueResolution")) {
        TagIssueResolution = doc["TagIssueResolution"].GetString();
    }
    if (doc.HasMember("ParallelJobs")) {
        ParallelJobs = doc["ParallelJobs"].GetInt();
    }
    if (doc.HasMember("ContinueOnError")) {
        ContinueOnError = doc["ContinueOnError"].GetBool();
    }
    if (doc.HasMember("Playlists")) {
        Playlists = doc["Playlists"].GetBool();
    }
    if (doc.HasMember("SplitCueSheets")) {
        SplitCueSheets = doc["SplitCueSheets"].GetBool();
    }
    if (doc.HasMember("LossySources")) {
        LossySources = doc["LossySources"].GetString();
    }
    if (doc.HasMember("ReplayGain")) {
        ReplayGain = doc["ReplayGain"].GetString();
    }
    if (doc.HasMember("MetadataScanMaxThreads")) {
        MetadataScanMaxThreads = doc["MetadataScanMaxThreads"].GetInt();
    }
    if (doc.HasMember("DecodeWorkers")) {
        DecodeWorkers = doc["DecodeWorkers"].GetInt();
    }
    if (doc.HasMember("CatalogExtensions")) {
        CatalogExtensions.clear();
        for (const auto& extension : doc["CatalogExtensions"].GetArray()) {
            CatalogExtensions.emplace_back(extension.GetString());
            std::ranges::transform(CatalogExtensions.back(), CatalogExtensions.back().begin(),
                [](unsigned char character) {
                    return static_cast<char>(std::tolower(character));
                });
        }
    }
    if (doc.HasMember("MinMatchingTracksForDuplicate") && doc["MinMatchingTracksForDuplicate"].IsInt()) {
        MinMatchingTracksForDuplicate = doc["MinMatchingTracksForDuplicate"].GetInt();
    }
    if (doc.HasMember("SizeMatchPercentageThreshold") && doc["SizeMatchPercentageThreshold"].IsInt()) {
        SizeMatchPercentageThreshold = doc["SizeMatchPercentageThreshold"].GetInt();
    }
    if (doc.HasMember("RecursionDirectorySearchDepth") && doc["RecursionDirectorySearchDepth"].IsInt()) {
        RecursionDirectorySearchDepth = doc["RecursionDirectorySearchDepth"].GetInt();
    }
    if (doc.HasMember("AlbumsSplitThreshold") && doc["AlbumsSplitThreshold"].IsInt()) {
        AlbumsSplitThreshold = doc["AlbumsSplitThreshold"].GetInt();
    }
    if (doc.HasMember("JsonBatchTargetBytes")) {
        JsonBatchTargetBytes = doc["JsonBatchTargetBytes"].GetUint64();
    }
    if (doc.HasMember("DuplicateDurationToleranceSeconds")) {
        DuplicateDurationToleranceSeconds = doc["DuplicateDurationToleranceSeconds"].GetDouble();
    }
    if (doc.HasMember("DuplicateFuzzyNames")) {
        DuplicateFuzzyNames = doc["DuplicateFuzzyNames"].GetBool();
    }
    if (doc.HasMember("DuplicateStripEditionText")) {
        DuplicateStripEditionText = doc["DuplicateStripEditionText"].GetBool();
    }
    if (doc.HasMember("DuplicatePartialMatches")) {
        DuplicatePartialMatches = doc["DuplicatePartialMatches"].GetBool();
    }
    if (doc.HasMember("DuplicatePartialMinCoverage")) {
        DuplicatePartialMinCoverage = doc["DuplicatePartialMinCoverage"].GetInt();
    }
    
    return true;
}
